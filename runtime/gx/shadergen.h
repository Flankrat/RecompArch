// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <cstring>
#include <string>

// Everything that changes the generated vertex shader.
struct VSKey
{
    uint32_t components;
    uint32_t numTexGens;
    uint32_t dualTex;
    uint32_t texMtxInfo[8];
    uint32_t postMtxInfo[8];
    uint32_t chan[4];          // color0, color1, alpha0, alpha1 control registers
    uint32_t numColorChans;
    bool operator==(const VSKey& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
};

// Everything that changes the generated pixel shader.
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
    uint32_t alphaFunc;        // comp0/comp1/logic (refs are constants)
    uint32_t zTexType;         // type | op << 2
    uint32_t fogType;          // fsel | proj << 3 | range << 4
    uint32_t pixelFormat;
    uint32_t dstAlphaEnable;
    uint32_t perPixelDepth;    // the shader writes the depth: a z texture (late z) or z freeze
    uint32_t flags;            // PSF_* below (0 in keys recorded before them: none of these)
    bool operator==(const PSKey& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
};

// PSKey::flags. (The field used to be an unused, always-zero one, so the key lists recorded in
// shadercache/ and data/shadercache/ before these existed stay valid: their states had none.)
enum : uint32_t
{
    PSF_DITHER = 1u << 0,        // RGBA6 EFB with dithering on (BP 0x41 bit 2): the 2x2 Bayer dither
    PSF_EARLY_Z = 1u << 1,       // depth test before texturing (PE z compare location): early tests
    PSF_ZFREEZE = 1u << 2,       // z freeze (GenMode bit 19): depth from the last triangle's slope
    PSF_LOGIC_HELP = 1u << 3,    // a logic op blending can only approximate: the shader's part of it
    PSF_LOGIC_SHIFT = 4,         // ... with the logic op in bits 4-7
    // a native logic op through an integer target (GfxCaps::logicOpUintTarget, D3D11.1): the
    // colour is written as the EFB's bytes, 0-255, so the logic op works on its bits (Dolphin's
    // uint_output)
    PSF_UINT_OUT = 1u << 8,
    // per-pixel lighting (Dolphin's EnablePixelLighting, g_pixelLighting): the pixel shader lights
    // each pixel from the interpolated normal and position instead of the vertex colours being lit
    PSF_PIXEL_LIGHTING = 1u << 9,
    // manual texture sampling (Dolphin's FastTextureSampling off, for the games its settings
    // give it: the Just Dance series' videos): the shader reads the texels and filters them the
    // console's way (PSConstants::texMode), not with the host GPU's sampler
    PSF_MANUAL_SAMPLING = 1u << 10,
};

// Per-pixel lighting on (config.h perPixelLighting), set once before any shader is made: the
// vertex shaders then pass the unlit vertex colours, the normal and the position to the pixel
// shaders (which have PSF_PIXEL_LIGHTING), as Dolphin's VertexShaderGen does with
// bEnablePixelLighting. A restart applies a change (the ubershaders are made once, at start).
extern bool g_pixelLighting;
// GX's depth clipping with clip distances (GfxCaps::clipDistance; set once, before any shader is
// made, by Renderer_Init): every vertex shader writes SV_ClipDistance0 as (z + w, -z) of GX's
// clip-space position (z already scaled by 1 - 1e-7, as Dolphin's clipDepth), so a vertex
// outside GX's depth range (-w <= z <= 0) is clipped whatever the host does with depth. The
// host clips by the viewport's depth range only when GX's fits it (renderer.cpp
// DepthRangeInViewport); otherwise depth is clamped, and without these, geometry GX clips
// (beyond its near or far plane) was drawn squashed onto the plane. As Dolphin's
// VertexShaderGen with backend_depth_clamp (o.clipDist0/1). Needs vkd3d-shader 2.0+ for the
// Vulkan/OpenGL backends (1.19's HLSL compiler rejected the semantic).
extern bool g_gxClipDistance;
// The TEV stages' inputs masked to 8 bits one value at a time ("int4(c & 255, a & 255)")
// instead of with one vector AND ("int4(c, a) & int4(255,255,255,255)"): ARM Mali's shader
// compiler gets an AND of two integer vectors wrong when one isn't constant (the result is
// the constant vector, so every TEV input read 255). Set from GfxCaps::brokenVectorBitwiseAnd,
// as Dolphin's BUG_BROKEN_VECTOR_BITWISE_AND (PixelShaderGen WriteStage); the same in the
// ubershader (SCALAR_TEV_MASK). The source text differs, so its own cache entries.
extern bool g_gxScalarTevMask;
// Anti-aliasing's interpolation of the pixel shaders' inputs, as Dolphin's
// GetInterpolationQualifier: "" without it, "centroid " with MSAA (the values from inside the
// triangle, not a sample point outside it at its edge), "sample " with SSAA (the pixel shader
// runs once per sample). Set once at start, before any shader is made (renderer.cpp).
extern const char* g_interpModifier;

// The GX lighting functions in HLSL (lightColor, lightFactor, lighting), shared by the
// ubershaders and the per-pixel lighting pixel shaders. They read the XF memory through xf,
// xf3() and xfu(), which the shader declares before them.
extern const char* const kGxLightingHLSL;
// A pixel shader's per-pixel lighting: the XF memory (t8), kGxLightingHLSL and
// PixelLighting(col0, col1, normal, viewPos), which lights the colours. The shader's PSConst
// has PSConstants' lightChan, lightMat and lightMisc.
std::string PixelLightingHLSL();

// The alpha test's result from its functions alone (PSKey::alphaFunc): 1 always passes, 0
// always fails, -1 depends on the alpha (Dolphin's AlphaTest::TestResult)
int AlphaTestPretest(uint32_t alphaFunc);

std::string GenerateVertexShader(const VSKey& key);
std::string GeneratePixelShader(const PSKey& key);

// Constant buffer layouts shared with the generator
struct alignas(16) VSConstants
{
    float proj[4][4];
    float depth[4];            // x = farZ/2^24, y = zRange/2^24, z = flip x sign, w = flip y sign
    int32_t materials[4][4];   // amb0, amb1, mat0, mat1 (0..255)
    float pixelOffset[4];      // xy: the pixel centre correction (7/12 on the console), in clip units
    float missingColor[4];     // the colour of a vertex without one (Dolphin's MissingColorValue)
    float cachedNormal[4];     // the last normal, tangent and binormal loaded, for vertices
    float cachedTangent[4];    // without them (Dolphin: VertexLoaderManager's normal_cache)
    float cachedBinormal[4];
    float linePt[4];           // lines and points: viewport width (2 wd), height (-2 ht), line width, point size (pixels)
    int32_t linePtTex[4];      // texcoords offset on lines (bit i), on points, line and point offset divisors (0: none)
    // vertex rounding (Dolphin's VertexRounding, for the games its settings give it): x 1 when on,
    // yz the viewport's size in native pixels (2 wd, 2 ht)
    float vertexRound[4];
};

struct alignas(16) PSConstants
{
    int32_t colors[4][4];      // prev/c0/c1/c2 initial register values
    int32_t konst[4][4];
    int32_t alphaRef[4];       // ref0, ref1, dstAlpha value
    int32_t texDim[8][4];      // w, h, 0, 0
    int32_t indTexScale[4][4]; // per ind stage: shift s, shift t
    int32_t indTexMtx[6][4];   // 3 matrices x 2 rows: m0, m1, m2, scale shift
    int32_t zBias[2][4];       // ztexture: [0] = component weights, [1].w = bias
    float fogF[4];             // a, c, center, viewport width
    int32_t fogI[4];           // 0, b_mag, 0, b_shift
    int32_t fogColor[4];
    float fogRange[3][4];
    float depthParams[4];      // x = farZ, y = zRange (24-bit units)
    int32_t zero[4];           // always 0: a uniform zero for the Adreno workaround (shadergen.cpp)
    float zSlope[4];           // z freeze: depth = z + x * dx + y * dy (x dx, y dy, z, 0), EFB pixels
    float efbScale[4];         // 1 / internal resolution (EFB pixels per render target pixel)
    // per-pixel lighting (PSF_PIXEL_LIGHTING): what the vertex shader's lighting has built in or
    // in its constants (VSKey::chan, VSConstants::materials), for the pixel shader's
    uint32_t lightChan[4];     // color0, color1, alpha0, alpha1 control registers
    int32_t lightMat[4][4];    // amb0, amb1, mat0, mat1 (0..255)
    uint32_t lightMisc[4];     // numColorChans, 0, 0, 0
    // manual texture sampling (PSF_MANUAL_SAMPLING), per texture map: x wrap s | wrap t << 2 |
    // mag linear << 4 | mip linear << 5 | min linear << 6 | diagonal LOD << 7, y the LOD bias,
    // z the least LOD, w the greatest (LODs in 1/16 levels; renderer.cpp ManualSamplerMode)
    int32_t texMode[8][4];
};
