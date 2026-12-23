// SPDX-License-Identifier: GPL-3.0-or-later
// The GLSL side of the GX shader generators (shader_language.h).
#include "shader_language.h"
#include "shadergen.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

ShaderLanguage g_shaderLanguage = ShaderLanguage::HLSL;
bool g_glslDualSource = true;

bool NativeShadersWanted()
{
    const char* const setting = std::getenv("RECOMP_NATIVE_SHADERS");
    return setting && *setting == '1';
}

std::string ShaderText(const char* markedText)
{
    std::string text;
    text.reserve(std::strlen(markedText));
    const char* at = markedText;
    while (const char* open = std::strstr(at, "@{"))
    {
        const char* divider = std::strstr(open, "@|");
        const char* close = divider ? std::strstr(divider, "@}") : nullptr;
        if (!close) break;   // (an unfinished mark stays in the text, where the compiler reports it)
        text.append(at, open);
        if (ShaderIsGlsl())
            text.append(divider + 2, close);
        else
            text.append(open + 2, divider);
        at = close + 2;
    }
    text.append(at);
    return text;
}

namespace
{
// HLSL's names for GLSL's types and functions (the list is Dolphin's, with the few more this
// project's text uses). round: HLSL's rounds halves to even; GLSL's round() may go either way.
const char* const kHlslNames =
    "#define float2 vec2\n"
    "#define float3 vec3\n"
    "#define float4 vec4\n"
    "#define uint2 uvec2\n"
    "#define uint3 uvec3\n"
    "#define uint4 uvec4\n"
    "#define int2 ivec2\n"
    "#define int3 ivec3\n"
    "#define int4 ivec4\n"
    "#define frac fract\n"
    "#define lerp mix\n"
    "#define round roundEven\n"
    "#define asuint floatBitsToUint\n"
    "#define asfloat uintBitsToFloat\n"
    "#define ddx_coarse dFdxCoarse\n"
    "#define ddy_coarse dFdyCoarse\n";

// Where Direct3D defines a result that GLSL leaves open, the shaders use these. Each keeps
// Direct3D 11's rule, which the vkd3d-shader path keeps too:
//   normalize  a zero vector gives NaN (0 * infinity), not whatever the driver's normalize gives
//   max, clamp a NaN counts as missing: the other operand is the result
//   toInt      a float too big for an int gives the nearest int, and NaN gives 0. GLSL's int() of such
//              a value is undefined: x86 gives -2147483648, so an over-bright light would turn black
struct GlslFunction
{
    const char* call;   // what a use looks like in the text
    const char* definition;
};
const GlslFunction kGlslD3DFunctions[] = {
    {"normalize(",
     "float3 d3dNormalize(float3 value) { return value * inversesqrt(dot(value, value)); }\n"
     "#define normalize d3dNormalize\n"},
    {"max(",
     "float d3dMax(float known, float value) { return value > known ? value : known; }\n"
     "float2 d3dMax(float2 known, float2 value) { return float2(d3dMax(known.x, value.x), d3dMax(known.y, value.y)); }\n"
     "int d3dMax(int left, int right) { return max(left, right); }\n"
     "#define max d3dMax\n"},
    {"toInt",
     "int toInt(float value) { return isnan(value) ? 0 : value >= 2147483648.0 ? 2147483647 : value <= -2147483648.0 ? int(0x80000000u) : int(value); }\n"
     "int2 toInt2(float2 value) { return int2(toInt(value.x), toInt(value.y)); }\n"
     "int3 toInt3(float3 value) { return int3(toInt(value.x), toInt(value.y), toInt(value.z)); }\n"},
    {"clampFloat(", "float clampFloat(float value, float low, float high) { return value > low ? min(value, high) : low; }\n"},
};
}   // namespace

std::string GlslShader(bool vertexStage, uint32_t vertexInputs, uint32_t textures, bool readsXf, const std::string& body)
{
    const bool vulkan = g_shaderLanguage == ShaderLanguage::GlslVulkan;
    char interfaceLine[96];
    std::snprintf(interfaceLine, sizeof(interfaceLine), "//@ stage=%s inputs=%x textures=%x xf=%d\n", vertexStage ? "vertex" : "pixel",
                  vertexInputs, textures, readsXf ? 1 : 0);
    std::string text = "#version 450 core\n";
    text += interfaceLine;
    // texelFetch and textureSize of a Vulkan texture without its sampler (console-exact sampling)
    if (vulkan && body.find("TEXTURE_TYPE") != std::string::npos) text += "#extension GL_EXT_samplerless_texture_functions : require\n";
    text += kHlslNames;
    text += vulkan ? "#define TEXTURE_TYPE texture2D\n" : "#define TEXTURE_TYPE sampler2D\n";
    for (const GlslFunction& function : kGlslD3DFunctions)
        if (body.find(function.call) != std::string::npos) text += function.definition;
    return text + body;
}

// The binding numbers are the ones each backend already uses for its vkd3d-shader path, so its
// descriptor sets and texture units serve both (gfx_vulkan.cpp ShaderBindings, gfx_opengl.cpp)
std::string GlslConstantBlock(bool vertexStage, const char* name)
{
    const char* const binding = vertexStage ? "0" : "1";
    const char* const set = g_shaderLanguage == ShaderLanguage::GlslVulkan ? "set = 0, " : "";
    return std::string("layout(std140, ") + set + "binding = " + binding + ") uniform " + name;
}

std::string GlslXfBuffer(bool vertexStage)
{
    std::string declaration;
    if (g_shaderLanguage == ShaderLanguage::GlslVulkan)
        declaration = "layout(set = 0, binding = 2) uniform textureBuffer xf;\n";
    else   // (OpenGL: a texture unit of its own per stage)
        declaration = std::string("layout(binding = ") + (vertexStage ? "16" : "8") + ") uniform samplerBuffer xf;\n";
    return declaration + "float xfWord(uint wordIndex) { return texelFetch(xf, int(wordIndex)).r; }\n";
}

std::string GlslTextures(uint32_t textures)
{
    const bool vulkan = g_shaderLanguage == ShaderLanguage::GlslVulkan;
    std::string text;
    for (uint32_t index = 0; index < 8; ++index)
    {
        if (((textures >> index) & 1u) == 0) continue;
        const std::string number = std::to_string(index);
        if (vulkan)
        {
            text += "layout(set = 0, binding = " + std::to_string(3 + index) + ") uniform texture2D tex" + number + ";\n";
            text += "layout(set = 0, binding = " + std::to_string(11 + index) + ") uniform sampler samp" + number + ";\n";
        }
        else
            text += "layout(binding = " + number + ") uniform sampler2D tex" + number + ";\n";
    }
    text += vulkan ? "#define SAMPLED(index) sampler2D(tex##index, samp##index)\n" : "#define SAMPLED(index) tex##index\n";
    return text;
}

std::string GlslVertexOutputs(uint32_t texgenCount)
{
    // (declared again because OpenGL asks for that in a program of one stage. Not `invariant`: on
    // NVIDIA and Mesa the specialised shaders and the ubershader give the same positions without it,
    // and with it a few pixels differ from the vkd3d-shader path)
    std::string text = "out gl_PerVertex\n{\n    float4 gl_Position;\n";
    if (g_shaderLanguage == ShaderLanguage::GlslVulkan) text += "    float gl_PointSize;\n";
    if (g_gxClipDistance) text += "    float gl_ClipDistance[2];\n";
    text += "};\n";
    auto add = [&text](uint32_t location, const char* type, const std::string& name) {
        text += "layout(location = " + std::to_string(location) + ") out " + type + " " + name + ";\n";
    };
    add(kGlslVaryingColor0, "float4", "outChannelColor0");
    add(kGlslVaryingColor0 + 1, "float4", "outChannelColor1");
    add(kGlslVaryingClipPosition, "float4", "outGxClipPosition");
    if (g_pixelLighting)
    {
        add(kGlslVaryingNormal, "float3", "outLightingNormal");
        add(kGlslVaryingViewPosition, "float3", "outLightingViewPosition");
    }
    for (uint32_t index = 0; index < texgenCount; ++index)
        add(kGlslVaryingTexture0 + index, "float3", "outGeneratedCoordinate" + std::to_string(index));
    return text;
}
