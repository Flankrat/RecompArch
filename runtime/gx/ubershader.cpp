// SPDX-License-Identifier: GPL-2.0-only
//
// RecompArch's ubershaders (ubershader.h), ported from Dolphin's (VideoCommon/UberShaderVertex.cpp,
// UberShaderPixel.cpp, UberShaderCommon.cpp for the shared parts): one vertex and one pixel shader
// that read the GX state from constants instead of having it built in. They compute the same
// thing as the specialised shaders (GenerateVertexShader / GeneratePixelShader), so a draw looks
// the same with either; each choice the generator makes for one state is a branch on a constant
// here.
//
// Note: some HLSL lines here are still shared with the old shader generator, which came from
// BlackKnightRecomp (yunophilia, GPL-2.0-only); relicense unit C3e replaces them.
//
// Written for every HLSL compiler the backends use (Microsoft's for D3D11, vkd3d-shader's for
// Vulkan and under Wine/Proton). The pixel shader's TEV stages and indirect stages run in real
// loops ([loop]) up to the counts in the constants, as Dolphin's UberShaderPixel.cpp does
// ("for(uint stage = 0u; stage <= num_stages; stage++)"): the counts come from a constant
// buffer, so every pixel of a draw takes the same trip count and texture sampling inside keeps
// its derivatives. (Unrolled 16 times over, with eight texture cases per sample, the shader was
// so big that the Adreno 830's driver lost the GPU device on its first frames.) The vertex
// shader's short loops stay unrolled. The state's choices are plain branches on constants, and
// values picked by a state field go through small if-chains instead of indexing arrays or
// vectors at run time.
#include "ubershader.h"
#include "vertex_loader.h"

#include <cstddef>
#include <cstring>

void Uber_FillVS(UberVSParams& u, const VSKey& k)
{
    memset(&u, 0, sizeof(u));
    u.misc[0] = k.components;
    u.misc[1] = k.numTexGens;
    u.misc[2] = k.dualTex;
    u.misc[3] = k.numColorChans;
    memcpy(u.texMtxInfo, k.texMtxInfo, sizeof(u.texMtxInfo));
    memcpy(u.postMtxInfo, k.postMtxInfo, sizeof(u.postMtxInfo));
    memcpy(u.chan, k.chan, sizeof(u.chan));
}

void Uber_FillPS(UberPSParams& u, const PSKey& k)
{
    memset(&u, 0, sizeof(u));
    u.misc0[0] = k.numTevStages;
    u.misc0[1] = k.numTexGens;
    u.misc0[2] = k.numIndStages;
    u.misc0[3] = k.indOrder;
    u.misc1[0] = k.alphaFunc;
    u.misc1[1] = k.zTexType;
    u.misc1[2] = k.fogType;
    u.misc1[3] = k.pixelFormat;
    u.misc2[0] = k.dstAlphaEnable;
    u.misc2[1] = k.perPixelDepth;
    u.misc2[2] = k.flags;
    memcpy(u.colorComb, k.colorComb, sizeof(u.colorComb));
    memcpy(u.alphaComb, k.alphaComb, sizeof(u.alphaComb));
    memcpy(u.tevInd, k.tevInd, sizeof(u.tevInd));
    memcpy(u.tevOrder, k.tevOrder, sizeof(u.tevOrder));
    memcpy(u.ksel, k.ksel, sizeof(u.ksel));
}

// ---------------------------------------------------------------------- vertex ubershader
// (vertex input, XF memory and helpers as in the specialised vertex shader; VSConst, then UberVS)
static const char* kUberVS = R"(
Buffer<float> xf : register(t0);
cbuffer VSConst : register(b0)
{
    row_major float4x4 proj;
    float4 depthp;
    int4 materials[4];
    float4 pixelOffset;
    float4 missingColor;
    float4 cachedNormal;
    float4 cachedTangent;
    float4 cachedBinormal;
    float4 linePt;
    int4 linePtTex;
    float4 vertexRound;
    uint4 u_misc;          // components, numTexGens, dualTex, numColorChans
    uint4 u_texMtx[2];
    uint4 u_postMtx[2];
    uint4 u_chan;          // color0, color1, alpha0, alpha1
};
float4 xrow(uint r) { uint b = r * 4; return float4(xf[b], xf[b + 1], xf[b + 2], xf[b + 3]); }
// Vertex rounding (Dolphin's VertexShaderGen, games its settings give VertexRounding): a vertex
// of 2D geometry (w = 1) moved to the nearest whole pixel of the console's screen, not the
// host's, so pieces of a 2D picture drawn side by side meet at a higher internal resolution
float2 VertexRound(float4 p)
{
    if (vertexRound.x == 0.0 || p.w != 1.0) return p.xy;
    float2 half_ = vertexRound.yz * 0.5;
    float2 ss = round((p.xy + 1.0) * half_);
    return ss / half_ - 1.0;
}
// Lines and points are drawn as quads (renderer.cpp ExpandLinesPoints): each corner moved out
// by half the line width / point size, as Dolphin's VS expansion (ShaderGenCommon.cpp
// GenerateLineOffset, GenerateVSLineExpansion, GenerateVSPointExpansion). mtx.z bits 8-12:
// right corner, bottom corner, line, point, the line is taller than wide (caps left and right).
float2 LinePtOffset(uint ex)
{
    float sx = (ex & 1u) != 0 ? 1.0 : -1.0;
    if ((ex & 4u) != 0)
        return (ex & 16u) != 0 ? float2(sx * linePt.z / linePt.x, 0.0) : float2(0.0, sx * -linePt.z / linePt.y);
    float2 sgn = float2(sx, (ex & 2u) != 0 ? -1.0 : 1.0);
    return sgn * linePt.ww / linePt.xy;
}
float3 LinePtTex(uint ex, uint i, float3 t)
{
    if ((ex & 4u) != 0 && (ex & 1u) != 0 && linePtTex.z != 0 && ((uint(linePtTex.x) >> i) & 1u) != 0)
        t.x += 1.0 / float(linePtTex.z);
    if ((ex & 8u) != 0 && linePtTex.w != 0 && ((uint(linePtTex.y) >> i) & 1u) != 0)
    {
        float m = 1.0 / float(linePtTex.w);
        t.xy += float2((ex & 1u) != 0 ? m : 0.0, (ex & 2u) != 0 ? m : 0.0);
    }
    return t;
}
float3 nrow(uint b) { return float3(xf[b], xf[b + 1], xf[b + 2]); }
float3 xf3(uint b) { return float3(xf[b], xf[b + 1], xf[b + 2]); }
uint xfu(uint b) { return asuint(xf[b]); }
bool isNaN(float x) { return (asuint(x) & 0x7FFFFFFF) > 0x7F800000; }
uint pick4(uint4 v, uint i) { return i == 0 ? v.x : i == 1 ? v.y : i == 2 ? v.z : v.w; }
uint texMtxInfo(uint i) { return pick4(u_texMtx[i >> 2], i & 3); }
uint postMtxInfo(uint i) { return pick4(u_postMtx[i >> 2], i & 3); }
struct VSIn
{
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float3 bin : BINORMAL;
    float3 tan : TANGENT;
    float4 col0 : COLOR0;
    float4 col1 : COLOR1;
    float2 tex0 : TEXCOORD0;
    float2 tex1 : TEXCOORD1;
    float2 tex2 : TEXCOORD2;
    float2 tex3 : TEXCOORD3;
    float2 tex4 : TEXCOORD4;
    float2 tex5 : TEXCOORD5;
    float2 tex6 : TEXCOORD6;
    float2 tex7 : TEXCOORD7;
    uint3 mtx : BLENDINDICES;
};
struct VSOut
{
    float4 pos : SV_Position;
    float4 col0 : COLOR0;
    float4 col1 : COLOR1;
    float4 clipPos : TEXCOORD8;
#if PIXEL_LIGHTING
    float3 normal : TEXCOORD9;
    float3 viewPos : TEXCOORD10;
#endif
    float3 tex0 : TEXCOORD0;
    float3 tex1 : TEXCOORD1;
    float3 tex2 : TEXCOORD2;
    float3 tex3 : TEXCOORD3;
    float3 tex4 : TEXCOORD4;
    float3 tex5 : TEXCOORD5;
    float3 tex6 : TEXCOORD6;
    float3 tex7 : TEXCOORD7;
#if CLIP_DISTANCE
    float2 clipDist : SV_ClipDistance0;   // GX's depth clipping (shadergen.h g_gxClipDistance); last
#endif
};
float2 texIn(VSIn v, uint t)
{
    return t == 0 ? v.tex0 : t == 1 ? v.tex1 : t == 2 ? v.tex2 : t == 3 ? v.tex3 : t == 4 ? v.tex4 : t == 5 ? v.tex5 : t == 6 ? v.tex6 : v.tex7;
}
float3 texOut(VSOut o, uint t)
{
    return t == 0 ? o.tex0 : t == 1 ? o.tex1 : t == 2 ? o.tex2 : t == 3 ? o.tex3 : t == 4 ? o.tex4 : t == 5 ? o.tex5 : t == 6 ? o.tex6 : o.tex7;
}
)";

// The GX lighting (kGxLightingHLSL, declared in shadergen.h): the vertex ubershader's, and
// with per-pixel lighting the pixel shaders' too (Dolphin's GenerateLightingShaderHeader goes
// into both its vertex and its pixel shaders the same way). xf, xf3() and xfu() come before it.
const char* const kGxLightingHLSL = R"(
// (the lights' loops: unrolled in the vertex ubershader; the pixel shaders run them as real loops,
// as Dolphin's ubershaders do, since eight inlined copies of lightFactor per loop made each pixel
// shader take a second to compile)
#ifndef LIGHT_LOOP
#define LIGHT_LOOP [unroll]
#endif
int4 lightColor(uint i) { uint c = xfu(0x300 + i * 16 + 3); return int4(c >> 24, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF); }
// one light's factor, from the channel control register's attenuation and diffuse functions
// (XF AttenuationFunc, DiffuseFunc); the caller multiplies it by the light's colour
float lightFactor(uint reg, uint light, float3 pos, float3 n)
{
    uint diffuse = (reg >> 7) & 3, attnFn = (reg >> 9) & 3;
    uint b = 0x300 + light * 16;
    float3 ldir;
    float attn;
    if (attnFn == 1)
    {
        ldir = normalize(xf3(b + 10) - pos.xyz);
        attn = (dot(n, ldir) >= 0.0) ? max(0.0, dot(n, xf3(b + 13))) : 0.0;
        float3 cosAttn = xf3(b + 4);
        float3 distAttn = diffuse == 0 ? xf3(b + 7) : normalize(xf3(b + 7));
        attn = max(0.0, dot(cosAttn, float3(1.0, attn, attn * attn))) / dot(distAttn, float3(1.0, attn, attn * attn));
    }
    else if (attnFn == 3)
    {
        ldir = xf3(b + 10) - pos.xyz;
        float dist2 = dot(ldir, ldir); float dist = sqrt(dist2); ldir = ldir / dist;
        attn = max(0.0, dot(ldir, xf3(b + 13)));
        attn = max(0.0, xf[b + 4] + xf[b + 5] * attn + xf[b + 6] * attn * attn) / dot(xf3(b + 7), float3(1.0, dist, dist2));
    }
    else
    {
        ldir = normalize(xf3(b + 10) - pos.xyz);
        attn = 1.0;
        if (length(ldir) == 0.0) ldir = n;
    }
    if (diffuse == 0) return attn;
    return diffuse == 2 ? attn * max(0.0, dot(ldir, n)) : attn * dot(ldir, n);
}

// one lighting channel's result; c and a are its colour and alpha control registers
float4 lighting(uint c, uint a, int4 matU, int4 ambU, float4 base, float3 pos, float3 n)
{
    bool cMatVtx = (c & 1) != 0, aMatVtx = (a & 1) != 0;
    int4 mat = cMatVtx ? int4(round(base * 255.0)) : matU;
    int4 lacc = int4(255, 255, 255, 255);
    if (c & 2) lacc = (c & 0x40) ? int4(round(base * 255.0)) : ambU;
    if (aMatVtx != cMatVtx) mat.w = aMatVtx ? int(round(base.w * 255.0)) : matU.w;
    lacc.w = 255;
    if (a & 2) lacc.w = (a & 0x40) ? int(round(base.w * 255.0)) : ambU.w;
    uint cmask = ((c >> 2) & 0xF) | (((c >> 11) & 0xF) << 4);
    uint amask = ((a >> 2) & 0xF) | (((a >> 11) & 0xF) << 4);
    LIGHT_LOOP for (uint i = 0; i < 8; i++)
        if ((c & 2) && ((cmask >> i) & 1))
            lacc.rgb += int3(round(lightFactor(c, i, pos, n) * float3(lightColor(i).rgb)));
    LIGHT_LOOP for (uint j = 0; j < 8; j++)
        if ((a & 2) && ((amask >> j) & 1))
            lacc.a += int(round(lightFactor(a, j, pos, n) * float(lightColor(j).a)));
    lacc = clamp(lacc, 0, 255);
    return float4((mat * (lacc + (lacc >> 7))) >> 8) / 255.0;
}
)";

static const char* kUberVSMain = R"(
VSOut main(VSIn v)
{
    VSOut o;
    uint comps = u_misc.x, ntex = u_misc.y, dualTex = u_misc.z, nchan = u_misc.w;
    uint mtx[9] = { v.mtx.x & 0xFF, (v.mtx.x >> 8) & 0xFF, (v.mtx.x >> 16) & 0xFF, v.mtx.x >> 24, v.mtx.y & 0xFF, (v.mtx.y >> 8) & 0xFF, (v.mtx.y >> 16) & 0xFF, v.mtx.y >> 24, v.mtx.z & 0xFF };
    float4 rawpos = float4(v.pos, 1.0);
    uint pidx = mtx[0];
    float4 pos = float4(dot(xrow(pidx), rawpos), dot(xrow(pidx + 1), rawpos), dot(xrow(pidx + 2), rawpos), 1.0);
    uint nb = 0x100 + (pidx & 31) * 3;
    bool hasN = (comps & VC_NRM) != 0, hasNBT = (comps & VC_NBT) != 0;
    // (a vertex without a normal / tangent / binormal uses the last one loaded, as the
    // specialised vertex shader does)
    float3 rn = hasN ? v.nrm : (any(cachedNormal.xyz != 0.0) ? cachedNormal.xyz : float3(0, 0, 1));
    float3 rt = hasNBT ? v.tan : cachedTangent.xyz, rb = hasNBT ? v.bin : cachedBinormal.xyz;
    float3 n = normalize(float3(dot(nrow(nb), rn), dot(nrow(nb + 3), rn), dot(nrow(nb + 6), rn)));
    float3 _t = float3(dot(nrow(nb), rt), dot(nrow(nb + 3), rt), dot(nrow(nb + 6), rt));
    float3 _b = float3(dot(nrow(nb), rb), dot(nrow(nb + 3), rb), dot(nrow(nb + 6), rb));
    bool c0 = (comps & VC_COL0) != 0, c1 = (comps & VC_COL1) != 0;
    float4 vc0 = c0 ? v.col0 : (c1 ? v.col1 : missingColor);
    float4 vc1 = (c0 && c1) ? v.col1 : missingColor;
    float4 lit0 = lighting(u_chan.x, u_chan.z, materials[2], materials[0], vc0, pos.xyz, n);
    float4 lit1 = lighting(u_chan.y, u_chan.w, materials[3], materials[1], vc1, pos.xyz, n);
    o.col0 = lit0;
    o.col1 = lit1;
    if (nchan == 0) o.col0 = float4(0, 0, 0, 0);
    if (nchan < 2) o.col1 = float4(0, 0, 0, 0);
#if PIXEL_LIGHTING
    // per-pixel lighting: the pixel shader lights the unlit colours
    o.col0 = vc0;
    o.col1 = vc1;
    o.normal = n;
    o.viewPos = pos.xyz;
#endif

    o.tex0 = o.tex1 = o.tex2 = o.tex3 = o.tex4 = o.tex5 = o.tex6 = o.tex7 = float3(0, 0, 0);
    [unroll] for (uint i = 0; i < 8; i++)
    {
        if (i < ntex)
        {
            uint info = texMtxInfo(i);
            uint projection = (info >> 1) & 1, inputForm = (info >> 2) & 1, type = (info >> 4) & 7;
            uint srcRow = (info >> 7) & 31, embossSrc = (info >> 12) & 7, embossLight = (info >> 15) & 7;
            float4 coord = float4(0.0, 0.0, 1.0, 1.0);
            if (srcRow == 0) coord.xyz = rawpos.xyz;
            else if (srcRow == 1) { if (hasN) coord.xyz = v.nrm; }
            else if (srcRow == 3) { if (hasNBT) coord.xyz = v.tan; }
            else if (srcRow == 4) { if (hasNBT) coord.xyz = v.bin; }
            else if (srcRow >= 5)
            {
                uint t = srcRow - 5;
                if (t < 8 && (comps & (VC_TEX0 << t))) coord = float4(texIn(v, t), 1.0, 1.0);
            }
            if (inputForm == 0) coord.z = 1.0;
            if (isNaN(coord.x)) coord.x = 1.0; if (isNaN(coord.y)) coord.y = 1.0; if (isNaN(coord.z)) coord.z = 1.0;
            float3 r;
            if (type == 0)
            {
                uint t = mtx[1 + i];
                if (projection) r = float3(dot(xrow(t), coord), dot(xrow(t + 1), coord), dot(xrow(t + 2), coord));
                else r = float3(dot(xrow(t), coord), dot(xrow(t + 1), coord), 1.0);
            }
            else if (type == 1)
            {
                float3 ldir = normalize(xf3(0x300 + embossLight * 16 + 10) - pos.xyz);
                r = texOut(o, embossSrc < i ? embossSrc : 0) + float3(dot(ldir, _t), dot(ldir, _b), 0.0);
            }
            else if (type == 2) r = float3(lit0.x, lit0.y, 1.0);
            else r = float3(lit1.x, lit1.y, 1.0);
            if (dualTex && type == 0)
            {
                uint post = postMtxInfo(i);
                uint r0 = (post & 0x3F) * 4, r1 = ((post + 1) & 0x3F) * 4, r2 = ((post + 2) & 0x3F) * 4;
                if ((post >> 8) & 1) r = normalize(r);
                float4 rp = float4(r, 1.0);
                r = float3(dot(float4(xf[0x200 + r0], xf[0x201 + r0], xf[0x202 + r0], xf[0x203 + r0]), rp),
                           dot(float4(xf[0x200 + r1], xf[0x201 + r1], xf[0x202 + r1], xf[0x203 + r1]), rp),
                           dot(float4(xf[0x200 + r2], xf[0x201 + r2], xf[0x202 + r2], xf[0x203 + r2]), rp));
            }
            if (type == 0 && r.z == 0.0) r.xy = clamp(r.xy / 2.0, float2(-1.0, -1.0), float2(1.0, 1.0));
            if (i == 0) o.tex0 = r; else if (i == 1) o.tex1 = r; else if (i == 2) o.tex2 = r; else if (i == 3) o.tex3 = r;
            else if (i == 4) o.tex4 = r; else if (i == 5) o.tex5 = r; else if (i == 6) o.tex6 = r; else o.tex7 = r;
        }
    }

    o.pos = mul(proj, pos);
    uint ex = v.mtx.z >> 8;
    if ((ex & 12u) != 0)
    {
        o.pos.xy += LinePtOffset(ex) * o.pos.w;
        o.tex0 = LinePtTex(ex, 0u, o.tex0); o.tex1 = LinePtTex(ex, 1u, o.tex1); o.tex2 = LinePtTex(ex, 2u, o.tex2);
        o.tex3 = LinePtTex(ex, 3u, o.tex3); o.tex4 = LinePtTex(ex, 4u, o.tex4); o.tex5 = LinePtTex(ex, 5u, o.tex5);
        o.tex6 = LinePtTex(ex, 6u, o.tex6); o.tex7 = LinePtTex(ex, 7u, o.tex7);
    }
    o.clipPos = o.pos;
    o.pos.z = o.pos.z * (1.0 - 1e-7);
#if CLIP_DISTANCE
    // GX keeps -w <= z <= 0, tested after the scale above as Dolphin does (VideoCommon/
    // UberShaderVertex.cpp, 44f6a70: clipDepth); unscaled, Sonic's near-plane geometry is clipped
    // (the specialised vertex shader does the same)
    o.clipDist = float2(o.pos.z + o.pos.w, -o.pos.z);
#endif
    o.pos.z = o.pos.w * depthp.x + o.pos.z * depthp.y;
    o.pos.xy *= depthp.zw;
    o.pos.xy += pixelOffset.xy * o.pos.w;
    o.pos.xy = VertexRound(o.pos);   // (vertex rounding, as in the specialised shader)
    o.pos.x += pixelOffset.z * (o.pos.w - pixelOffset.w);   // (stereoscopic 3D: per-eye shift)
    return o;
}
)";

// The cbuffers kUberVS and kUberPS declare are filled byte for byte from UberVSConstants and
// UberPSConstants (renderer.cpp), so each must list the same members in the same order with the
// same array sizes. HLSL gives every int4/uint4/float4 (and each array element) its own 16-byte
// register, and every C++ member here is a multiple of 16 bytes, so the C++ offsets are the HLSL
// ones. A member missing on one side moves everything after it (a missing texMode once made the
// pixel ubershader read its TEV state 128 bytes early and draw nothing). Register counts below:
// change them only together with the HLSL declarations.
static_assert(sizeof(VSConstants) == 17 * 16 && offsetof(UberVSConstants, u) == 17 * 16 &&
              sizeof(UberVSConstants) == 23 * 16, "kUberVS's VSConst must mirror UberVSConstants");
static_assert(offsetof(PSConstants, texMode) == 45 * 16 && sizeof(PSConstants) == 53 * 16 &&
              offsetof(UberPSConstants, u) == 53 * 16 && sizeof(UberPSConstants) == 72 * 16,
              "kUberPS's PSConst must mirror UberPSConstants");

// ---------------------------------------------------------------------- pixel ubershader
static const char* kUberPS = R"(
cbuffer PSConst : register(b0)
{
    int4 colors[4];
    int4 konst[4];
    int4 alphaRef;
    int4 texDim[8];
    int4 indScale[4];
    int4 indMtx[6];
    int4 zBias[2];
    float4 fogF;
    int4 fogI;
    int4 fogColor;
    float4 fogRange[3];
    float4 depthParams;
    int4 zero;
    float4 zSlope;
    float4 efbScale;
    uint4 lightChan;       // per-pixel lighting (shadergen.h PSConstants)
    int4 lightMat[4];
    uint4 lightMisc;
    int4 texMode[8];       // manual sampling only; unused here, but it holds the next members' place
    uint4 u_misc0;         // numTevStages, numTexGens, numIndStages, indOrder
    uint4 u_misc1;         // alphaFunc, zTexType, fogType, pixelFormat
    uint4 u_misc2;         // dstAlphaEnable, perPixelDepth, flags (PSF_*)
    uint4 u_cc[4];
    uint4 u_ac[4];
    uint4 u_ind[4];
    uint4 u_order[2];
    uint4 u_ksel[2];
};
Texture2D tex[8] : register(t0);
SamplerState samp[8] : register(s0);
//@@PIXEL_LIGHTING@@
int idot(int3 a, int3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
int idot(int4 a, int4 b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
uint pick4(uint4 v, uint i) { return i == 0 ? v.x : i == 1 ? v.y : i == 2 ? v.z : v.w; }
int ipick4(int4 v, uint i) { return i == 0 ? v.x : i == 1 ? v.y : i == 2 ? v.z : v.w; }
int ipick3(int3 v, uint i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }
int4 sampleTex(uint m, int2 uv)
{
    // (+0.5: a coordinate on a texel's edge stays in that texel; shadergen.cpp sampleTex)
    float2 c = (float2(uv) + 0.5) / (128.0 * float2(texDim[m].xy));
    float4 r;
    switch (m)
    {
    case 0: r = tex[0].Sample(samp[0], c); break;
    case 1: r = tex[1].Sample(samp[1], c); break;
    case 2: r = tex[2].Sample(samp[2], c); break;
    case 3: r = tex[3].Sample(samp[3], c); break;
    case 4: r = tex[4].Sample(samp[4], c); break;
    case 5: r = tex[5].Sample(samp[5], c); break;
    case 6: r = tex[6].Sample(samp[6], c); break;
    default: r = tex[7].Sample(samp[7], c); break;
    }
    return int4(round(r * 255.0));
}
// a swap table (shadergen.cpp swapStr): the four channels picked by the KSEL registers
int4 swapped(int4 v, uint table)
{
    uint rg = pick4(u_ksel[(table * 2) >> 2], (table * 2) & 3), ba = pick4(u_ksel[(table * 2 + 1) >> 2], (table * 2 + 1) & 3);
    return int4(ipick4(v, rg & 3), ipick4(v, (rg >> 2) & 3), ipick4(v, ba & 3), ipick4(v, (ba >> 2) & 3));
}
// the constant colours a KSEL selection picks: 0-7 the fractions 8/8 .. 1/8, then the konst
// registers' channels
int konstFrac(uint s) { return s == 0 ? 255 : s == 1 ? 223 : s == 2 ? 191 : s == 3 ? 159 : s == 4 ? 128 : s == 5 ? 96 : s == 6 ? 64 : 32; }
int4 konstReg(uint s) { uint idx = s & 3; return idx == 0 ? konst[0] : idx == 1 ? konst[1] : idx == 2 ? konst[2] : konst[3]; }
int3 konstColor(uint s)
{
    if (s < 8) { int v = konstFrac(s); return int3(v, v, v); }
    if (s < 12) return int3(0, 0, 0);
    int4 kk = konstReg(s);
    if (s < 16) return kk.rgb;
    if (s < 20) return kk.rrr;
    if (s < 24) return kk.ggg;
    if (s < 28) return kk.bbb;
    return kk.aaa;
}
int konstAlpha(uint s)
{
    if (s < 8) return konstFrac(s);
    if (s < 16) return 0;
    int4 kk = konstReg(s);
    if (s < 20) return kk.r;
    if (s < 24) return kk.g;
    if (s < 28) return kk.b;
    return kk.a;
}
struct Regs { int4 prev, c0, c1, c2, textemp, rastemp, konsttemp; };
int4 regOut(Regs g, uint i) { return i == 0 ? g.prev : i == 1 ? g.c0 : i == 2 ? g.c1 : g.c2; }
// a TEV stage's colour and alpha inputs by their selector values; the zero input comes from a
// uniform (the `zero` constant) instead of a literal, to work around an Adreno driver problem
int3 colorIn(Regs g, uint s)
{
    if (s >= 12) return s == 12 ? int3(255, 255, 255) : s == 13 ? int3(128, 128, 128) : s == 14 ? g.konsttemp.rgb : zero.rgb;
    int4 r = s < 8 ? regOut(g, s >> 1) : s < 10 ? g.textemp : g.rastemp;
    return (s & 1) ? r.aaa : r.rgb;
}
int alphaIn(Regs g, uint s)
{
    if (s < 4) return regOut(g, s).a;
    return s == 4 ? g.textemp.a : s == 5 ? g.rastemp.a : s == 6 ? g.konsttemp.a : 0;
}
// a TEV stage's regular (lerp) combiner, one component at a time
int tevRegular(int a, int b, int c, int d, uint bias, uint op, uint scale)
{
    int bv = bias == 1 ? 128 : bias == 2 ? -128 : 0;
    uint sl = scale == 1 ? 1 : scale == 2 ? 2 : 0;
    int dd = (d + bv) << sl;
    int lerp = ((a << 8) + (b - a) * (c + (c >> 7))) << sl;
    if (scale != 3) lerp += op ? 127 : 128;
    lerp = lerp >> 8;
    int r = op ? dd - lerp : dd + lerp;
    return scale == 3 ? r >> 1 : r;
}
// a TEV stage's comparison combiner (greater-than / equal on R, RG, RGB or each component): for
// colour component k
int tevCompare(int4 a, int4 b, int4 c, uint op, uint scale, uint k, bool alpha)
{
    bool hit;
    if (scale == 0) hit = op ? a.r == b.r : a.r > b.r;
    else if (scale == 1) { int x = idot(a.rgb, int3(1, 256, 0)), y = idot(b.rgb, int3(1, 256, 0)); hit = op ? x == y : x > y; }
    else if (scale == 2) { int x = idot(a.rgb, int3(1, 256, 65536)), y = idot(b.rgb, int3(1, 256, 65536)); hit = op ? x == y : x > y; }
    else
    {
        // per component (color), or alpha against alpha
        int x = alpha ? a.a : ipick4(a, k), y = alpha ? b.a : ipick4(b, k);
        hit = op ? x == y : x > y;
    }
    return hit ? (alpha ? c.a : ipick4(c, k)) : 0;
}
struct PSIn
{
    float4 pos : SV_Position;
    INTERP float4 col0 : COLOR0;
    INTERP float4 col1 : COLOR1;
    INTERP float4 clipPos : TEXCOORD8;
#if PIXEL_LIGHTING
    INTERP float3 normal : TEXCOORD9;
    INTERP float3 viewPos : TEXCOORD10;
#endif
    INTERP float3 tex0 : TEXCOORD0;
    INTERP float3 tex1 : TEXCOORD1;
    INTERP float3 tex2 : TEXCOORD2;
    INTERP float3 tex3 : TEXCOORD3;
    INTERP float3 tex4 : TEXCOORD4;
    INTERP float3 tex5 : TEXCOORD5;
    INTERP float3 tex6 : TEXCOORD6;
    INTERP float3 tex7 : TEXCOORD7;
};
struct PSOut
{
    float4 col : SV_Target0;
    float4 col1 : SV_Target1;
    float depth : SV_Depth;
};
float3 texIn(PSIn i, uint t)
{
    return t == 0 ? i.tex0 : t == 1 ? i.tex1 : t == 2 ? i.tex2 : t == 3 ? i.tex3 : t == 4 ? i.tex4 : t == 5 ? i.tex5 : t == 6 ? i.tex6 : i.tex7;
}
int2 fixUV(PSIn i, uint t, uint ntex)
{
    if (t >= ntex) return int2(0, 0);
    float3 tc = texIn(i, t);
    float2 uvf = (tc.z == 0.0) ? tc.xy : tc.xy / tc.z;
    return int2(uvf * float2(texDim[t].zw) * 128.0);
}

PSOut main(PSIn i)
{
    PSOut o;
#if PIXEL_LIGHTING
    PixelLighting(i.col0, i.col1, i.normal, i.viewPos);
#endif
    uint nstages = u_misc0.x, ntex = u_misc0.y, nind = u_misc0.z, indOrder = u_misc0.w;
    Regs g;
    g.prev = colors[0]; g.c0 = colors[1]; g.c1 = colors[2]; g.c2 = colors[3];
    g.rastemp = int4(0, 0, 0, 0); g.textemp = int4(0, 0, 0, 0); g.konsttemp = int4(0, 0, 0, 0);
    int4 rawtextemp = int4(0, 0, 0, 0);   // the last texture sampled, before its swap (the z texture's)
    int alphabump = 0;
    int3 tevcoord = int3(0, 0, 0);
    int2 wrappedcoord = int2(0, 0);

    // the indirect stages' texture values
    int3 iindtex0 = int3(0, 0, 0), iindtex1 = int3(0, 0, 0), iindtex2 = int3(0, 0, 0), iindtex3 = int3(0, 0, 0);
    [loop] for (uint is = 0; is < min(nind, 4u); is++)
    {
        {
            uint map = (indOrder >> (6 * is)) & 7, coord = (indOrder >> (6 * is + 3)) & 7;
            int3 v = int3(0, 0, 0);
            if (coord < ntex) v = sampleTex(map, fixUV(i, coord, ntex) >> indScale[is].xy).abg;
            if (is == 0) iindtex0 = v; else if (is == 1) iindtex1 = v; else if (is == 2) iindtex2 = v; else iindtex3 = v;
        }
    }

    [loop] for (uint n = 0; n < min(nstages, 16u); n++)
    {
        {
            uint ordReg = pick4(u_order[(n / 2) >> 2], (n / 2) & 3);
            uint ord = (ordReg >> ((n & 1) * 12)) & 0xFFF;
            uint texmap = ord & 7, texcoord = (ord >> 3) & 7, texEnable = (ord >> 6) & 1, chan = (ord >> 7) & 7;
            if (texcoord >= ntex) texcoord = 0;
            uint ind = pick4(u_ind[n >> 2], n & 3);
            uint bt = ind & 3, fmt = (ind >> 2) & 3, bias = (ind >> 4) & 7, bs = (ind >> 7) & 3, mid = (ind >> 9) & 15;
            uint sw = (ind >> 13) & 7, tw = (ind >> 16) & 7, fb = (ind >> 20) & 1;
            bool hasInd = bt < nind;
            int3 iind = bt == 0 ? iindtex0 : bt == 1 ? iindtex1 : bt == 2 ? iindtex2 : iindtex3;
            if (hasInd && bs != 0)
            {
                uint shift = fmt == 0 ? 0 : fmt == 1 ? 5 : fmt == 2 ? 4 : 3;
                alphabump = (ipick3(iind, bs - 1) << shift) & 248;
            }
            int2 fuv = fixUV(i, texcoord, ntex);
            int2 indtevtrans = int2(0, 0);
            if (hasInd && (mid & 3) != 0 && ntex > 0)
            {
                uint fshift = fmt == 0 ? 0 : fmt == 1 ? 3 : fmt == 2 ? 4 : 5;
                int3 crd = iind >> fshift;
                int badd = fmt == 0 ? -128 : 1;
                if (bias & 1) crd.x += badd;
                if (bias & 2) crd.y += badd;
                if (bias & 4) crd.z += badd;
                uint mtxIdx = 2 * ((mid & 3) - 1), mtxId = mid >> 2;
                int4 m0 = mtxIdx == 0 ? indMtx[0] : mtxIdx == 2 ? indMtx[2] : indMtx[4];
                int4 m1 = mtxIdx == 0 ? indMtx[1] : mtxIdx == 2 ? indMtx[3] : indMtx[5];
                if (mtxId == 0) indtevtrans = int2(idot(m0.xyz, crd), idot(m1.xyz, crd)) >> 3;
                else if (mtxId == 1) indtevtrans = int2(fuv * crd.xx) >> 8;
                else indtevtrans = int2(fuv * crd.yy) >> 8;
                if (m0.w >= 0) indtevtrans >>= m0.w; else indtevtrans <<= (-m0.w);
            }
            if (ntex > 0)
            {
                wrappedcoord.x = sw == 0 ? fuv.x : sw >= 6 ? 0 : fuv.x & (((256 >> (sw - 1)) << 7) - 1);
                wrappedcoord.y = tw == 0 ? fuv.y : tw >= 6 ? 0 : fuv.y & (((256 >> (tw - 1)) << 7) - 1);
                if (fb) tevcoord.xy += wrappedcoord + indtevtrans;
                else tevcoord.xy = wrappedcoord + indtevtrans;
                tevcoord.xy = (tevcoord.xy << 8) >> 8;
            }

            uint cc = pick4(u_cc[n >> 2], n & 3), ac = pick4(u_ac[n >> 2], n & 3);
            uint ca = (cc >> 12) & 15, cb = (cc >> 8) & 15, ccc = (cc >> 4) & 15, cd = cc & 15;
            uint aa = (ac >> 13) & 7, ab = (ac >> 10) & 7, acc = (ac >> 7) & 7, ad = (ac >> 4) & 7;
            uint rswap = ac & 3, tswap = (ac >> 2) & 3;
            // the rasterized colour the stage's order picks (channel 0 or 1, alpha bump, or
            // zero), swapped
            int4 ras = chan == 0 ? int4(round(i.col0 * 255.0)) : chan == 1 ? int4(round(i.col1 * 255.0)) :
                       chan == 5 ? int4(1, 1, 1, 1) * alphabump : chan == 6 ? int4(1, 1, 1, 1) * (alphabump | (alphabump >> 5)) : int4(0, 0, 0, 0);
            g.rastemp = swapped(ras, rswap);
            if (texEnable && ntex > 0) { rawtextemp = sampleTex(texmap, tevcoord.xy); g.textemp = swapped(rawtextemp, tswap); }
            else if (ntex == 0) g.textemp = int4(0, 0, 0, 0);
            else g.textemp = int4(255, 255, 255, 255);
            uint ks = pick4(u_ksel[(n / 2) >> 2], (n / 2) & 3);
            uint kc = (n & 1) ? (ks >> 14) & 31 : (ks >> 4) & 31;
            uint ka = (n & 1) ? (ks >> 19) & 31 : (ks >> 9) & 31;
            g.konsttemp = int4(konstColor(kc), konstAlpha(ka));

#if SCALAR_TEV_MASK
            // ARM Mali: each input masked by itself (shadergen.h g_gxScalarTevMask; Dolphin's
            // BUG_BROKEN_VECTOR_BITWISE_AND)
            int4 ta = int4(colorIn(g, ca) & 255, alphaIn(g, aa) & 255);
            int4 tb = int4(colorIn(g, cb) & 255, alphaIn(g, ab) & 255);
            int4 tc = int4(colorIn(g, ccc) & 255, alphaIn(g, acc) & 255);
#else
            int4 ta = int4(colorIn(g, ca), alphaIn(g, aa)) & int4(255, 255, 255, 255);
            int4 tb = int4(colorIn(g, cb), alphaIn(g, ab)) & int4(255, 255, 255, 255);
            int4 tc = int4(colorIn(g, ccc), alphaIn(g, acc)) & int4(255, 255, 255, 255);
#endif
            int4 td = int4(colorIn(g, cd), alphaIn(g, ad));

            uint cbias = (cc >> 16) & 3, cop = (cc >> 18) & 1, cclamp = (cc >> 19) & 1, cscale = (cc >> 20) & 3, cdest = (cc >> 22) & 3;
            uint abias = (ac >> 16) & 3, aop = (ac >> 18) & 1, aclamp = (ac >> 19) & 1, ascale = (ac >> 20) & 3, adest = (ac >> 22) & 3;
            int3 rc;
            if (cbias != 3)
                rc = int3(tevRegular(ta.r, tb.r, tc.r, td.r, cbias, cop, cscale), tevRegular(ta.g, tb.g, tc.g, td.g, cbias, cop, cscale),
                          tevRegular(ta.b, tb.b, tc.b, td.b, cbias, cop, cscale));
            else
                rc = td.rgb + int3(tevCompare(ta, tb, tc, cop, cscale, 0, false), tevCompare(ta, tb, tc, cop, cscale, 1, false),
                                   tevCompare(ta, tb, tc, cop, cscale, 2, false));
            rc = cclamp ? clamp(rc, int3(0, 0, 0), int3(255, 255, 255)) : clamp(rc, int3(-1024, -1024, -1024), int3(1023, 1023, 1023));
            int ra = abias != 3 ? tevRegular(ta.a, tb.a, tc.a, td.a, abias, aop, ascale) : td.a + tevCompare(ta, tb, tc, aop, ascale, 3, true);
            ra = aclamp ? clamp(ra, 0, 255) : clamp(ra, -1024, 1023);
            if (cdest == 0) g.prev.rgb = rc; else if (cdest == 1) g.c0.rgb = rc; else if (cdest == 2) g.c1.rgb = rc; else g.c2.rgb = rc;
            if (adest == 0) g.prev.a = ra; else if (adest == 1) g.c0.a = ra; else if (adest == 2) g.c1.a = ra; else g.c2.a = ra;
        }
    }
    int4 prev = g.prev & 255;

    // alpha test
    uint afn = u_misc1.x;
    uint comp0 = afn & 7, comp1 = (afn >> 3) & 7, logic = (afn >> 6) & 3;
    bool p0 = comp0 == 0 ? false : comp0 == 1 ? prev.a < alphaRef.x : comp0 == 2 ? prev.a == alphaRef.x : comp0 == 3 ? prev.a <= alphaRef.x :
              comp0 == 4 ? prev.a > alphaRef.x : comp0 == 5 ? prev.a != alphaRef.x : comp0 == 6 ? prev.a >= alphaRef.x : true;
    bool p1 = comp1 == 0 ? false : comp1 == 1 ? prev.a < alphaRef.y : comp1 == 2 ? prev.a == alphaRef.y : comp1 == 3 ? prev.a <= alphaRef.y :
              comp1 == 4 ? prev.a > alphaRef.y : comp1 == 5 ? prev.a != alphaRef.y : comp1 == 6 ? prev.a >= alphaRef.y : true;
    bool alphaPass = logic == 0 ? (p0 && p1) : logic == 1 ? (p0 || p1) : logic == 2 ? (p0 != p1) : (p0 == p1);
    if (!alphaPass) discard;
    if (prev.a == 1) prev.a = 0;

    // depth (with z freeze, from the plane of the last triangle drawn before the freeze)
    uint flags = u_misc2.z;
    float2 screenpos = i.pos.xy * efbScale.xy;
    int zCoord = (flags & 4u) ? int(zSlope.z + zSlope.x * screenpos.x + zSlope.y * screenpos.y)
                              : int(depthParams.x) + int((i.clipPos.z / i.clipPos.w) * depthParams.y);
    zCoord = clamp(zCoord, 0, 16777215);
    uint zop = (u_misc1.y >> 2) & 3;
    if (zop != 0 && nstages > 0)
    {
        zCoord = idot(zBias[0], rawtextemp) + zBias[1].w + (zop == 1 ? zCoord : 0);
        zCoord = zCoord & 0xFFFFFF;
    }
    // (the specialized shader writes the depth only for a z texture; the rasterized one otherwise)
    o.depth = u_misc2.y ? float(zCoord) / 16777216.0 : i.pos.z;

    // RGBA6 dithering (flag bit 0: a 2x2 pattern added before the colour drops to 6 bits)
    if (flags & 1u)
    {
        int2 dither = int2(i.pos.xy) & 1;
        prev.rgb = (prev.rgb - (prev.rgb >> 6)) + (dither.x ^ dither.y) * 2 + dither.y;
    }

    // fog
    uint ftype = u_misc1.z;
    uint fsel = ftype & 7, fproj = (ftype >> 3) & 1, frange = (ftype >> 4) & 1;
    if (fsel >= 2)
    {
        float ze = fproj == 0 ? (fogF.x * 16777216.0) / float(fogI.y - (zCoord >> fogI.w)) : fogF.x * float(zCoord) / 16777216.0;
        if (frange)
        {
            float offset = (2.0 * (i.pos.x / fogF.w)) - 1.0 - fogF.z;
            float floatindex = clamp(9.0 - abs(offset) * 9.0, 0.0, 9.0);
            uint indexlower = uint(floatindex); uint indexupper = indexlower + 1u;
            float klower = fogRange[indexlower >> 2u][indexlower & 3u];
            float kupper = fogRange[indexupper >> 2u][indexupper & 3u];
            float kk = lerp(klower, kupper, frac(floatindex));
            ze *= sqrt(offset * offset + kk * kk) / kk;
        }
        float fog = clamp(ze - fogF.y, 0.0, 1.0);
        if (fsel == 4) fog = 1.0 - exp2(-8.0 * fog);
        else if (fsel == 5) fog = 1.0 - exp2(-8.0 * fog * fog);
        else if (fsel == 6) fog = exp2(-8.0 * (1.0 - fog));
        else if (fsel == 7) { fog = 1.0 - fog; fog = exp2(-8.0 * fog * fog); }
        int ifog = int(round(fog * 256.0));
        prev.rgb = (prev.rgb * (256 - ifog) + fogColor.rgb * ifog) >> 8;
    }

    // a logic op approximated by blending: the part the pixel shader does (the blend state does
    // the rest)
    if (flags & 8u)
    {
        uint lop = (flags >> 4) & 15u;
        if (lop == 0u || lop == 5u) prev = int4(0, 0, 0, 0);
        else if (lop == 12u) prev ^= 255;
        else if (lop == 15u || lop == 10u) prev = int4(255, 255, 255, 255);
    }

    bool rgba6 = u_misc1.w == 1;
    o.col.rgb = rgba6 ? float3(prev.rgb >> 2) / 63.0 : float3(prev.rgb) / 255.0;
    int outA = u_misc2.x ? alphaRef.z : prev.a;
    o.col.a = rgba6 ? float(outA >> 2) / 63.0 : float(outA) / 255.0;
    o.col1 = float4(0.0, 0.0, 0.0, float(prev.a) / 255.0);
    return o;
}
)";

static std::string WithDefines(const char* body)
{
    // the vertex component bits (vertex_loader.h), as the specialized shaders test them
    return "#define VC_NRM " + std::to_string((unsigned)VC_NRM) + "u\n#define VC_NBT " + std::to_string((unsigned)VC_NBT) +
           "u\n#define VC_COL0 " + std::to_string((unsigned)VC_COL0) + "u\n#define VC_COL1 " + std::to_string((unsigned)VC_COL1) +
           "u\n#define VC_TEX0 " + std::to_string((unsigned)VC_TEX0) + "u\n" +
           (g_pixelLighting ? "#define PIXEL_LIGHTING 1\n" : "") +   // (#if of an undefined name: 0)
           (g_gxClipDistance ? "#define CLIP_DISTANCE 1\n" : "") +   // (shadergen.h)
           (g_gxScalarTevMask ? "#define SCALAR_TEV_MASK 1\n" : "") +   // (shadergen.h: ARM Mali)
           "#define INTERP " + g_interpModifier + "\n" + body;   // (anti-aliasing's interpolation: shadergen.h)
}

std::string GenerateUberVertexShader() { return WithDefines((std::string(kUberVS) + kGxLightingHLSL + kUberVSMain).c_str()); }
std::string GenerateUberPixelShader()
{
    // per-pixel lighting's functions where the marker is (after the textures, before main)
    std::string ps = kUberPS;
    size_t at = ps.find("//@@PIXEL_LIGHTING@@");
    ps.replace(at, strlen("//@@PIXEL_LIGHTING@@"), g_pixelLighting ? PixelLightingHLSL() : std::string());
    return WithDefines(ps.c_str());
}
