// SPDX-License-Identifier: GPL-3.0-or-later
//
// GX shader generators (unit C3e): the shader keys, the constant blocks every specialised shader
// reads at register b0, the process-wide generator switches, the generator entry points, and the
// HLSL helper text shared with the ubershaders. That text is kept as string-literal macros so the
// ubershader raw strings can splice it in at compile time.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>

// ------------------------------------------------------------------------------------ keys

// Vertex shader key. Compared, hashed and stored as raw bytes; callers zero it before filling.
struct VSKey
{
    uint32_t components;
    uint32_t numTexGens;
    uint32_t dualTex;
    uint32_t texMtxInfo[8];
    uint32_t postMtxInfo[8];
    uint32_t chan[4];
    uint32_t numColorChans;

    bool operator==(const VSKey& other) const { return std::memcmp(this, &other, sizeof(VSKey)) == 0; }
};
static_assert(sizeof(VSKey) == 96, "VSKey is stored raw in the key lists");

// Pixel shader key, handled as raw bytes like VSKey.
struct PSKey
{
    uint32_t numTevStages;
    uint32_t numTexGens;
    uint32_t numIndStages;
    uint32_t colorComb[16];
    uint32_t alphaComb[16];
    uint32_t tevOrder[8];
    uint32_t tevInd[16];
    uint32_t ksel[8];
    uint32_t indOrder;
    uint32_t alphaFunc;
    uint32_t zTexType;
    uint32_t fogType;
    uint32_t pixelFormat;
    uint32_t dstAlphaEnable;
    uint32_t perPixelDepth;
    uint32_t flags;

    bool operator==(const PSKey& other) const { return std::memcmp(this, &other, sizeof(PSKey)) == 0; }
};
static_assert(sizeof(PSKey) == 300, "PSKey is stored raw in the key lists");

// PSKey::flags bits. Key files on disk hold these values: never renumber.
enum : uint32_t
{
    PSF_DITHER = 1u << 0,
    PSF_EARLY_Z = 1u << 1,
    PSF_ZFREEZE = 1u << 2,
    PSF_LOGIC_HELP = 1u << 3,
    PSF_LOGIC_SHIFT = 4,
    PSF_UINT_OUT = 1u << 8,
    PSF_PIXEL_LIGHTING = 1u << 9,
    PSF_MANUAL_SAMPLING = 1u << 10,
};

// ----------------------------------------------------------------------- constant blocks

// Vertex constants (b0). Each member is a whole number of 16-byte registers.
struct alignas(16) VSConstants
{
    float proj[4][4];
    float depth[4];
    int32_t materials[4][4];
    float pixelOffset[4];
    float missingColor[4];
    float cachedNormal[4];
    float cachedTangent[4];
    float cachedBinormal[4];
    float linePt[4];
    int32_t linePtTex[4];
    float vertexRound[4];
};
static_assert(sizeof(VSConstants) == 272, "VSConstants mirrors the HLSL constant buffer");

// Pixel constants (b0).
struct alignas(16) PSConstants
{
    int32_t colors[4][4];
    int32_t konst[4][4];
    int32_t alphaRef[4];
    int32_t texDim[8][4];
    int32_t indTexScale[4][4];
    int32_t indTexMtx[6][4];
    int32_t zBias[2][4];
    float fogF[4];
    int32_t fogI[4];
    int32_t fogColor[4];
    float fogRange[3][4];
    float depthParams[4];
    int32_t zero[4];
    float zSlope[4];
    float efbScale[4];
    uint32_t lightChan[4];
    int32_t lightMat[4][4];
    uint32_t lightMisc[4];
    int32_t texMode[8][4];
};
static_assert(sizeof(PSConstants) == 848, "PSConstants mirrors the HLSL constant buffer");

// ------------------------------------------------------------------- switches and entry points

extern bool g_pixelLighting;
extern bool g_gxClipDistance;
extern bool g_gxScalarTevMask;
extern const char* g_interpModifier;

// GX channel lighting text (defined with the ubershaders in ubershader.cpp).
extern const char* const kGxLightingHLSL;

std::string PixelLightingHLSL();
int AlphaTestPretest(uint32_t alphaFunc);
std::string GenerateVertexShader(const VSKey& key);
std::string GeneratePixelShader(const PSKey& key);

// ------------------------------------------------------------------- shared HLSL helper text
//
// Each helper function has its own macro, so a specialised shader can take only the helpers it
// calls (C3e addendum 4, A7: less text for the compiler to read). The group macros below join
// them into the full sets the ubershaders splice in; their text is the same as before the split.

// Picks one word of a uint4 by a run-time index, without indexing the vector.
#define SHARED_PICK4_HLSL \
    "uint pick4(uint4 words, uint componentIndex)\n" \
    "{\n" \
    "    if (componentIndex == 0u) return words.x;\n" \
    "    if (componentIndex == 1u) return words.y;\n" \
    "    return componentIndex == 2u ? words.z : words.w;\n" \
    "}\n"
#define SHARED_COMPONENT_PICK_HLSL SHARED_PICK4_HLSL

// Reads of the packed XF buffer. The including text declares `xf` (its register depends on the stage).
// xf3 and xrow call nrow, so nrow must come first.
#define SHARED_NROW_HLSL \
    "float3 nrow(uint firstWord)\n" \
    "{\n" \
    "    return float3(xf[firstWord], xf[firstWord + 1u], xf[firstWord + 2u]);\n" \
    "}\n"
#define SHARED_XF3_HLSL "float3 xf3(uint firstWord) { return nrow(firstWord); }\n"
#define SHARED_XROW_HLSL \
    "float4 xrow(uint rowIndex)\n" \
    "{\n" \
    "    uint firstWord = rowIndex * 4u;\n" \
    "    return float4(nrow(firstWord), xf[firstWord + 3u]);\n" \
    "}\n"
#define SHARED_XFU_HLSL "uint xfu(uint wordIndex) { return asuint(xf[wordIndex]); }\n"
#define SHARED_XF_READ_HELPERS_HLSL SHARED_NROW_HLSL SHARED_XF3_HLSL SHARED_XROW_HLSL SHARED_XFU_HLSL

// The vertex stage's XF buffer declaration, and the NaN test on the bit pattern.
#define SHARED_VERTEX_XF_BUFFER_HLSL "Buffer<float> xf : register(t0);\n"
#define SHARED_ISNAN_HLSL "bool isNaN(float value) { return (asuint(value) & 0x7FFFFFFFu) > 0x7F800000u; }\n"

// Vertex-stage helpers: the XF buffer at t0, its reads, the NaN bit test and the word pick.
#define SHARED_VERTEX_HELPERS_HLSL \
    SHARED_VERTEX_XF_BUFFER_HLSL \
    SHARED_XF_READ_HELPERS_HLSL \
    SHARED_ISNAN_HLSL \
    SHARED_COMPONENT_PICK_HLSL

// Pixel-stage helpers, one macro each: picks, the integer dot products (the int4 form calls the
// int3 form) and the normal-path texture sample (needs `tex`, `samp` and `texDim` declared first).
#define SHARED_IPICK4_HLSL \
    "int ipick4(int4 values, uint componentIndex)\n" \
    "{\n" \
    "    if (componentIndex == 0u) return values.x;\n" \
    "    if (componentIndex == 1u) return values.y;\n" \
    "    return componentIndex == 2u ? values.z : values.w;\n" \
    "}\n"
#define SHARED_IPICK3_HLSL \
    "int ipick3(int3 values, uint componentIndex)\n" \
    "{\n" \
    "    if (componentIndex == 0u) return values.x;\n" \
    "    return componentIndex == 1u ? values.y : values.z;\n" \
    "}\n"
#define SHARED_IDOT3_HLSL "int idot(int3 left, int3 right) { return left.x * right.x + left.y * right.y + left.z * right.z; }\n"
#define SHARED_IDOT4_HLSL "int idot(int4 left, int4 right) { return idot(left.xyz, right.xyz) + left.w * right.w; }\n"
#define SHARED_SAMPLE_NORMAL_PATH_HLSL \
    "int4 textureSampleNormalPath(uint textureMap, int2 fixedPointCoordinate)\n" \
    "{\n" \
    "    float2 samplePoint = (float2(fixedPointCoordinate) + 0.5) / (float2(texDim[textureMap].xy) * 128.0);\n" \
    "    float4 sampledValue;\n" \
    "    switch (textureMap)\n" \
    "    {\n" \
    "    case 0u: sampledValue = tex[0].Sample(samp[0], samplePoint); break;\n" \
    "    case 1u: sampledValue = tex[1].Sample(samp[1], samplePoint); break;\n" \
    "    case 2u: sampledValue = tex[2].Sample(samp[2], samplePoint); break;\n" \
    "    case 3u: sampledValue = tex[3].Sample(samp[3], samplePoint); break;\n" \
    "    case 4u: sampledValue = tex[4].Sample(samp[4], samplePoint); break;\n" \
    "    case 5u: sampledValue = tex[5].Sample(samp[5], samplePoint); break;\n" \
    "    case 6u: sampledValue = tex[6].Sample(samp[6], samplePoint); break;\n" \
    "    default: sampledValue = tex[7].Sample(samp[7], samplePoint); break;\n" \
    "    }\n" \
    "    return int4(round(sampledValue * 255.0));\n" \
    "}\n"

// The same helpers for GLSL where the text can't be shared: the XF memory is read with a fetch
// (xfWord, shader_language.h GlslXfBuffer) instead of an index.
#define SHARED_NROW_GLSL \
    "float3 nrow(uint firstWord)\n" \
    "{\n" \
    "    return float3(xfWord(firstWord), xfWord(firstWord + 1u), xfWord(firstWord + 2u));\n" \
    "}\n"
#define SHARED_XROW_GLSL \
    "float4 xrow(uint rowIndex)\n" \
    "{\n" \
    "    uint firstWord = rowIndex * 4u;\n" \
    "    return float4(nrow(firstWord), xfWord(firstWord + 3u));\n" \
    "}\n"
#define SHARED_XFU_GLSL "uint xfu(uint wordIndex) { return asuint(xfWord(wordIndex)); }\n"
#define SHARED_TEXTURE_COORDINATE_GLSL \
    "float2 textureCoordinateNormalPath(uint textureMap, int2 fixedPointCoordinate)\n" \
    "{\n" \
    "    return (float2(fixedPointCoordinate) + 0.5) / (float2(texDim[textureMap].xy) * 128.0);\n" \
    "}\n"
// (the ubershader's read of a map known only at run time)
#define SHARED_SAMPLE_ANY_MAP_GLSL \
    "int4 textureSampleNormalPath(uint textureMap, int2 fixedPointCoordinate)\n" \
    "{\n" \
    "    float2 samplePoint = textureCoordinateNormalPath(textureMap, fixedPointCoordinate);\n" \
    "    float4 sampledValue;\n" \
    "    switch (textureMap)\n" \
    "    {\n" \
    "    case 0u: sampledValue = texture(SAMPLED(0), samplePoint); break;\n" \
    "    case 1u: sampledValue = texture(SAMPLED(1), samplePoint); break;\n" \
    "    case 2u: sampledValue = texture(SAMPLED(2), samplePoint); break;\n" \
    "    case 3u: sampledValue = texture(SAMPLED(3), samplePoint); break;\n" \
    "    case 4u: sampledValue = texture(SAMPLED(4), samplePoint); break;\n" \
    "    case 5u: sampledValue = texture(SAMPLED(5), samplePoint); break;\n" \
    "    case 6u: sampledValue = texture(SAMPLED(6), samplePoint); break;\n" \
    "    default: sampledValue = texture(SAMPLED(7), samplePoint); break;\n" \
    "    }\n" \
    "    return int4(round(sampledValue * 255.0));\n" \
    "}\n"
#define SHARED_XF_READ_HELPERS_GLSL SHARED_NROW_GLSL SHARED_XF3_HLSL SHARED_XROW_GLSL SHARED_XFU_GLSL

// Pixel-stage helpers as one set (what the pixel ubershader splices in). Declares nothing the
// per-pixel lighting block declares.
#define SHARED_PIXEL_HELPERS_HLSL \
    SHARED_COMPONENT_PICK_HLSL \
    SHARED_IPICK4_HLSL \
    SHARED_IPICK3_HLSL \
    SHARED_IDOT3_HLSL \
    SHARED_IDOT4_HLSL \
    SHARED_SAMPLE_NORMAL_PATH_HLSL
