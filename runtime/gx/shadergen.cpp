// SPDX-License-Identifier: GPL-2.0-only
// HLSL generation for the GX transform/lighting unit and the TEV pixel pipeline.
// Semantics follow the hardware as documented by Dolphin's shader generators.
#include "shadergen.h"
#include "vertex_loader.h"

#include <format>

static void W(std::string& s, const std::string& t) { s += t; }

bool g_pixelLighting = false;
bool g_gxClipDistance = false;   // (shadergen.h)
bool g_gxScalarTevMask = false;  // (shadergen.h)
const char* g_interpModifier = "";

// Per-pixel lighting, as Dolphin's (PixelShaderGen.cpp WriteFragmentBody with
// per_pixel_lighting): the vertex colours reach the pixel shader unlit, and it lights them with
// the same lighting as the vertex shader's, from the interpolated normal (normalized again, as
// Dolphin's "frag_input.normal = normalize(Normal)") and view-space position. Dolphin builds
// the channels' setup into the pixel shader (its uid has the lighting uid); here it's in the
// constants (PSConstants lightChan / lightMat / lightMisc) and the lighting is the ubershaders'
// (Dolphin's ubershaders light per pixel the same way), so the pixel shader keys stay the size
// the shader key lists on disk were written with, and one shader serves every lighting setup.
// The lights are read from the XF memory, bound at t8 for the pixel shaders.
std::string PixelLightingHLSL()
{
    std::string s = R"(
#define LIGHT_LOOP [loop]
Buffer<float> xf : register(t8);
float3 xf3(uint b) { return float3(xf[b], xf[b + 1], xf[b + 2]); }
uint xfu(uint b) { return asuint(xf[b]); }
)";
    s += kGxLightingHLSL;
    s += R"(
void PixelLighting(inout float4 col0, inout float4 col1, float3 normal, float3 viewPos)
{
    float3 n = normalize(normal);
    uint nchan = lightMisc.x;
    // (as the vertex shader: a channel the TEV doesn't have is 0)
    if (nchan > 0) col0 = lighting(lightChan.x, lightChan.z, lightMat[2], lightMat[0], col0, viewPos, n);
    else col0 = float4(0, 0, 0, 0);
    if (nchan >= 2) col1 = lighting(lightChan.y, lightChan.w, lightMat[3], lightMat[1], col1, viewPos, n);
    else col1 = float4(0, 0, 0, 0);
}
)";
    return s;
}

// ---------------------------------------------------------------------- vertex shader
static const char* kVSCommon = R"(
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
// bit test instead of isnan(): Wine's d3dcompiler (vkd3d-shader, used by Proton) has no isnan
bool isNaN(float x) { return (asuint(x) & 0x7FFFFFFF) > 0x7F800000; }
int4 lightColor(uint i) { uint c = xfu(0x300 + i * 16 + 3); return int4(c >> 24, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF); }
)";

static void GenLight(std::string& s, uint32_t chanReg, int light, bool alpha)
{
    uint32_t diffuse = (chanReg >> 7) & 3;
    uint32_t attn = (chanReg >> 9) & 3;
    std::string swz = alpha ? "a" : "rgb";
    std::string cmp = alpha ? "" : "3";
    std::string b = std::format("0x{:X}", 0x300 + light * 16);
    // attn (XF AttenuationFunc): 0 = none, 1 = specular, 2 = directional, 3 = spot
    if (attn == 1)
    {
        W(s, std::format("\t\tldir = normalize(xf3({0} + 10) - pos.xyz);\n", b));
        W(s, std::format("\t\tattn = (dot(n, ldir) >= 0.0) ? max(0.0, dot(n, xf3({0} + 13))) : 0.0;\n", b));
        W(s, std::format("\t\tcosAttn = xf3({0} + 4);\n", b));
        W(s, std::format("\t\tdistAttn = {1}(xf3({0} + 7));\n", b, diffuse == 0 ? "" : "normalize"));
        W(s, "\t\tattn = max(0.0, dot(cosAttn, float3(1.0, attn, attn * attn))) / dot(distAttn, float3(1.0, attn, attn * attn));\n");
    }
    else if (attn == 3)
    {
        W(s, std::format("\t\tldir = xf3({0} + 10) - pos.xyz;\n", b));
        W(s, "\t\tdist2 = dot(ldir, ldir); dist = sqrt(dist2); ldir = ldir / dist;\n");
        W(s, std::format("\t\tattn = max(0.0, dot(ldir, xf3({0} + 13)));\n", b));
        W(s, std::format("\t\tattn = max(0.0, xf[{0} + 4] + xf[{0} + 5] * attn + xf[{0} + 6] * attn * attn) / dot(xf3({0} + 7), float3(1.0, dist, dist2));\n", b));
    }
    else
    {
        W(s, std::format("\t\tldir = normalize(xf3({0} + 10) - pos.xyz);\n", b));
        W(s, "\t\tattn = 1.0;\n");
        W(s, "\t\tif (length(ldir) == 0.0) ldir = n;\n");
    }
    if (diffuse == 0)
        W(s, std::format("\t\tlacc.{0} += int{1}(round(attn * float{1}(lightColor({2}).{0})));\n", swz, cmp, light));
    else
        W(s, std::format("\t\tlacc.{0} += int{1}(round(attn * {3}dot(ldir, n)) * float{1}(lightColor({2}).{0})));\n", swz, cmp, light,
                         diffuse == 2 ? "max(0.0, " : "("));
}

static void GenLightingChannel(std::string& s, const VSKey& k, int j)
{
    uint32_t c = k.chan[j];
    uint32_t a = k.chan[j + 2];
    W(s, std::format("float4 lighting{}(float4 base, float3 pos, float3 n)\n{{\n", j));
    W(s, "\tint4 lacc; float3 ldir, cosAttn, distAttn; float dist, dist2, attn;\n");
    bool cMatVtx = c & 1, aMatVtx = a & 1;
    W(s, cMatVtx ? "\tint4 mat = int4(round(base * 255.0));\n" : std::format("\tint4 mat = materials[{}];\n", j + 2));
    if (c & 2)
        W(s, (c & 0x40) ? "\tlacc = int4(round(base * 255.0));\n" : std::format("\tlacc = materials[{}];\n", j));
    else
        W(s, "\tlacc = int4(255, 255, 255, 255);\n");
    if (aMatVtx != cMatVtx)
        W(s, aMatVtx ? "\tmat.w = int(round(base.w * 255.0));\n" : std::format("\tmat.w = materials[{}].w;\n", j + 2));
    if (a & 2)
        W(s, (a & 0x40) ? "\tlacc.w = int(round(base.w * 255.0));\n" : std::format("\tlacc.w = materials[{}].w;\n", j));
    else
        W(s, "\tlacc.w = 255;\n");
    auto mask = [](uint32_t r) { return ((r >> 2) & 0xF) | (((r >> 11) & 0xF) << 4); };
    if (c & 2)
        for (int i = 0; i < 8; i++)
            if (mask(c) & (1 << i)) { W(s, "\t{\n"); GenLight(s, c, i, false); W(s, "\t}\n"); }
    if (a & 2)
        for (int i = 0; i < 8; i++)
            if (mask(a) & (1 << i)) { W(s, "\t{\n"); GenLight(s, a, i, true); W(s, "\t}\n"); }
    W(s, "\tlacc = clamp(lacc, 0, 255);\n");
    W(s, "\treturn float4((mat * (lacc + (lacc >> 7))) >> 8) / 255.0;\n}\n");
}

std::string GenerateVertexShader(const VSKey& k)
{
    std::string s = kVSCommon;
    // clipPos precedes the texcoords so its register does not depend on the texgen
    // count (the XF and BP texgen counts can disagree between the two stages)
    W(s, "struct VSOut\n{\n\tfloat4 pos : SV_Position;\n\tfloat4 col0 : COLOR0;\n\tfloat4 col1 : COLOR1;\n\tfloat4 clipPos : TEXCOORD8;\n");
    // per-pixel lighting: the normal and the view-space position (Dolphin's Normal and WorldPos
    // varyings), also before the texcoords
    if (g_pixelLighting) W(s, "\tfloat3 normal : TEXCOORD9;\n\tfloat3 viewPos : TEXCOORD10;\n");
    for (uint32_t i = 0; i < k.numTexGens; i++) W(s, std::format("\tfloat3 tex{0} : TEXCOORD{0};\n", i));
    // GX's depth clipping (g_gxClipDistance): last, so the pixel shader's inputs keep their places
    if (g_gxClipDistance) W(s, "\tfloat2 clipDist : SV_ClipDistance0;\n");
    W(s, "};\n");
    GenLightingChannel(s, k, 0);
    GenLightingChannel(s, k, 1);

    // the vertex's inputs: only the parts this vertex format has (VertexMaskOf: the renderer sends
    // those, packed), so a vertex isn't sent with all of HostVertex's 132 bytes
    {
        uint32_t m = VertexMaskOf(k.components);
        W(s, "struct VSIn\n{\n\tfloat3 pos : POSITION;\n");
        if (m & GfxVtx_Nrm) W(s, "\tfloat3 nrm : NORMAL;\n");
        if (m & GfxVtx_Bin) W(s, "\tfloat3 bin : BINORMAL;\n");
        if (m & GfxVtx_Tan) W(s, "\tfloat3 tan : TANGENT;\n");
        for (int c = 0; c < 2; c++)
            if (m & (GfxVtx_Col0 << c)) W(s, std::format("\tfloat4 col{0} : COLOR{0};\n", c));
        for (int t = 0; t < 8; t++)
            if (m & (GfxVtx_Tex0 << t)) W(s, std::format("\tfloat2 tex{0} : TEXCOORD{0};\n", t));
        W(s, "\tuint3 mtx : BLENDINDICES;\n};\n");
    }
    W(s, "VSOut main(VSIn v)\n{\n\tVSOut o;\n");
    W(s, "\tuint mtx[9] = { v.mtx.x & 0xFF, (v.mtx.x >> 8) & 0xFF, (v.mtx.x >> 16) & 0xFF, v.mtx.x >> 24, v.mtx.y & 0xFF, (v.mtx.y >> 8) & 0xFF, (v.mtx.y >> 16) & 0xFF, v.mtx.y >> 24, v.mtx.z & 0xFF };\n");
    W(s, "\tfloat4 rawpos = float4(v.pos, 1.0);\n");
    W(s, "\tuint pidx = mtx[0];\n");
    W(s, "\tfloat4 pos = float4(dot(xrow(pidx), rawpos), dot(xrow(pidx + 1), rawpos), dot(xrow(pidx + 2), rawpos), 1.0);\n");
    W(s, "\tuint nb = 0x100 + (pidx & 31) * 3;\n");
    // A vertex without a normal (or tangent and binormal) uses the last one loaded, as on the
    // console (Dolphin: VertexShaderGen's I_CACHED_NORMAL / _TANGENT / _BINORMAL). Before any
    // was loaded the cache is zero, and the normal is then (0, 0, 1) instead of a NaN.
    bool hasN = k.components & VC_NRM;
    bool hasNBT = k.components & VC_NBT;
    W(s, std::format("\tfloat3 rn = {};\n", hasN ? "v.nrm" : "(any(cachedNormal.xyz != 0.0) ? cachedNormal.xyz : float3(0, 0, 1))"));
    W(s, std::format("\tfloat3 rt = {};\n\tfloat3 rb = {};\n", hasNBT ? "v.tan" : "cachedTangent.xyz", hasNBT ? "v.bin" : "cachedBinormal.xyz"));
    W(s, "\tfloat3 n = normalize(float3(dot(nrow(nb), rn), dot(nrow(nb + 3), rn), dot(nrow(nb + 6), rn)));\n");
    W(s, "\tfloat3 _t = float3(dot(nrow(nb), rt), dot(nrow(nb + 3), rt), dot(nrow(nb + 6), rt));\n");
    W(s, "\tfloat3 _b = float3(dot(nrow(nb), rb), dot(nrow(nb + 3), rb), dot(nrow(nb + 6), rb));\n");

    // vertex colors: color1 only used for channel 1 if both present
    bool c0 = k.components & VC_COL0, c1 = k.components & VC_COL1;
    // (a missing colour is the game's MissingColorValue in Dolphin's settings, white by default)
    W(s, std::format("\tfloat4 vc0 = {};\n", c0 ? "v.col0" : (c1 ? "v.col1" : "missingColor")));
    W(s, std::format("\tfloat4 vc1 = {};\n", (c0 && c1) ? "v.col1" : "missingColor"));
    // both channels are lit even when fewer are in use: the colour texgens read them (Dolphin:
    // vertex_lighting_0/1; Cel Damage)
    W(s, "\tfloat4 lit0 = lighting0(vc0, pos.xyz, n);\n");
    W(s, "\tfloat4 lit1 = lighting1(vc1, pos.xyz, n);\n");
    W(s, "\to.col0 = lit0;\n\to.col1 = lit1;\n");
    if (k.numColorChans == 0) W(s, "\to.col0 = float4(0,0,0,0);\n");
    if (k.numColorChans < 2) W(s, "\to.col1 = float4(0,0,0,0);\n");
    // per-pixel lighting: the colours unlit, for the pixel shader to light (Dolphin's
    // VertexShaderGen: "the vertex colors are passed through unmodified so we can evaluate the
    // lighting in the pixel shader"); the colour texgens below still read the vertex's lighting
    if (g_pixelLighting) W(s, "\to.col0 = vc0;\n\to.col1 = vc1;\n\to.normal = n;\n\to.viewPos = pos.xyz;\n");

    // texgen
    for (uint32_t i = 0; i < k.numTexGens; i++)
    {
        uint32_t info = k.texMtxInfo[i];
        uint32_t projection = (info >> 1) & 1;
        uint32_t inputForm = (info >> 2) & 1;
        uint32_t type = (info >> 4) & 7;
        uint32_t srcRow = (info >> 7) & 31;
        uint32_t embossSrc = (info >> 12) & 7;
        uint32_t embossLight = (info >> 15) & 7;
        W(s, "\t{\n\t\tfloat4 coord = float4(0.0, 0.0, 1.0, 1.0);\n");
        switch (srcRow)
        {
        case 0: W(s, "\t\tcoord.xyz = rawpos.xyz;\n"); break;
        case 1: if (hasN) W(s, "\t\tcoord.xyz = v.nrm;\n"); break;
        case 2: break;
        case 3: if (hasNBT) W(s, "\t\tcoord.xyz = v.tan;\n"); break;
        case 4: if (hasNBT) W(s, "\t\tcoord.xyz = v.bin;\n"); break;
        default:
        {
            uint32_t t = srcRow - 5;
            if (t < 8 && (k.components & (VC_TEX0 << t)))
                W(s, std::format("\t\tcoord = float4(v.tex{0}.x, v.tex{0}.y, 1.0, 1.0);\n", t));
            break;
        }
        }
        if (inputForm == 0) W(s, "\t\tcoord.z = 1.0;\n");
        W(s, "\t\tif (isNaN(coord.x)) coord.x = 1.0; if (isNaN(coord.y)) coord.y = 1.0; if (isNaN(coord.z)) coord.z = 1.0;\n");
        W(s, "\t\tfloat3 r;\n");
        if (type == 0)
        {
            W(s, std::format("\t\tuint t = mtx[{}];\n", 1 + i));
            if (projection)
                W(s, "\t\tr = float3(dot(xrow(t), coord), dot(xrow(t + 1), coord), dot(xrow(t + 2), coord));\n");
            else
                W(s, "\t\tr = float3(dot(xrow(t), coord), dot(xrow(t + 1), coord), 1.0);\n");
        }
        else if (type == 1)
        {
            // emboss: shift previous texcoord by the light direction in tangent space
            W(s, std::format("\t\tfloat3 ldir = normalize(xf3(0x{:X} + 10) - pos.xyz);\n", 0x300 + embossLight * 16));
            W(s, std::format("\t\tr = o.tex{} + float3(dot(ldir, _t), dot(ldir, _b), 0.0);\n", embossSrc < i ? embossSrc : 0));
        }
        else if (type == 2)
            W(s, "\t\tr = float3(lit0.x, lit0.y, 1.0);\n");
        else
            W(s, "\t\tr = float3(lit1.x, lit1.y, 1.0);\n");

        if (k.dualTex && type == 0)
        {
            // the post-transform matrix's three rows (row numbers wrap at 64, as Dolphin's
            // VertexShaderGen reads them)
            uint32_t post = k.postMtxInfo[i];
            uint32_t r0 = (post & 0x3F) * 4, r1 = ((post + 1) & 0x3F) * 4, r2 = ((post + 2) & 0x3F) * 4;
            if ((post >> 8) & 1) W(s, "\t\tr = normalize(r);\n");
            W(s, std::format("\t\tfloat4 rp = float4(r, 1.0);\n"
                             "\t\tr = float3(dot(float4(xf[0x200+{0}],xf[0x201+{0}],xf[0x202+{0}],xf[0x203+{0}]), rp), "
                             "dot(float4(xf[0x200+{1}],xf[0x201+{1}],xf[0x202+{1}],xf[0x203+{1}]), rp), "
                             "dot(float4(xf[0x200+{2}],xf[0x201+{2}],xf[0x202+{2}],xf[0x203+{2}]), rp));\n", r0, r1, r2));
        }
        // hardware special case when q is 0 (Dolphin: neheGX lesson 8, Rogue Squadron 3)
        if (type == 0) W(s, "\t\tif (r.z == 0.0) r.xy = clamp(r.xy / 2.0, float2(-1.0, -1.0), float2(1.0, 1.0));\n");
        W(s, std::format("\t\to.tex{} = r;\n\t}}\n", i));
    }

    W(s, "\to.pos = mul(proj, pos);\n");
    W(s, "\tuint ex = v.mtx.z >> 8;\n\tif ((ex & 12u) != 0)\n\t{\n\t\to.pos.xy += LinePtOffset(ex) * o.pos.w;\n");
    for (uint32_t i = 0; i < k.numTexGens; i++) W(s, std::format("\t\to.tex{0} = LinePtTex(ex, {0}u, o.tex{0});\n", i));
    W(s, "\t}\n");
    W(s, "\to.clipPos = o.pos;\n");
    // GX depth: farZ + zRange * z/w (z/w in [-1, 0]); host depth = gx / 2^24
    W(s, "\to.pos.z = o.pos.z * (1.0 - 1e-7);\n");
    // GX clips to -w <= z <= 0 (near: z + w >= 0, far: -z >= 0), before z is mapped to the depth
    // range below (g_gxClipDistance). Tested on z after the (1 - 1e-7) scale above, as Dolphin
    // does (VideoCommon/VertexShaderGen.cpp, 44f6a70: clipDepth, its Sonic Adventure/Unleashed
    // fix). Sonic games draw right on the near plane (z = -w); with the unscaled z, float rounding
    // puts that a hair outside and it is clipped (Black Knight rendered every frame black).
    if (g_gxClipDistance) W(s, "\to.clipDist = float2(o.pos.z + o.pos.w, -o.pos.z);\n");
    W(s, "\to.pos.z = o.pos.w * depthp.x + o.pos.z * depthp.y;\n");
    W(s, "\to.pos.xy *= depthp.zw;\n");
    W(s, "\to.pos.xy += pixelOffset.xy * o.pos.w;\n");
    // vertex rounding (renderer.cpp FillVSConstants; Dolphin's VertexShaderGen): 2D geometry
    // (w = 1) snapped to whole native pixels, so a higher internal resolution doesn't leave
    // seams between its pieces
    W(s, "\to.pos.xy = VertexRound(o.pos);\n");
    // stereoscopic 3D (renderer.cpp; Dolphin's geometry shader): the eye's horizontal offset,
    // in proportion to the depth (w) less the convergence (0 when off, or for 2D)
    W(s, "\to.pos.x += pixelOffset.z * (o.pos.w - pixelOffset.w);\n");
    W(s, "\treturn o;\n}\n");
    return s;
}

// ---------------------------------------------------------------------- pixel shader
static const char* kColorIn[16] = {
    "prev.rgb", "prev.aaa", "c0.rgb", "c0.aaa", "c1.rgb", "c1.aaa", "c2.rgb", "c2.aaa",
    "textemp.rgb", "textemp.aaa", "rastemp.rgb", "rastemp.aaa", "int3(255,255,255)", "int3(128,128,128)", "konsttemp.rgb", "int3(0,0,0)",
};
static const char* kAlphaIn[8] = { "prev.a", "c0.a", "c1.a", "c2.a", "textemp.a", "rastemp.a", "konsttemp.a", "0" };
static const char* kOut[4] = { "prev", "c0", "c1", "c2" };
static const char* kKC[32] = {
    "int3(255,255,255)", "int3(223,223,223)", "int3(191,191,191)", "int3(159,159,159)", "int3(128,128,128)", "int3(96,96,96)", "int3(64,64,64)", "int3(32,32,32)",
    "int3(0,0,0)", "int3(0,0,0)", "int3(0,0,0)", "int3(0,0,0)",
    "konst[0].rgb", "konst[1].rgb", "konst[2].rgb", "konst[3].rgb",
    "konst[0].rrr", "konst[1].rrr", "konst[2].rrr", "konst[3].rrr",
    "konst[0].ggg", "konst[1].ggg", "konst[2].ggg", "konst[3].ggg",
    "konst[0].bbb", "konst[1].bbb", "konst[2].bbb", "konst[3].bbb",
    "konst[0].aaa", "konst[1].aaa", "konst[2].aaa", "konst[3].aaa",
};
static const char* kKA[32] = {
    "255", "223", "191", "159", "128", "96", "64", "32",
    "0", "0", "0", "0", "0", "0", "0", "0",
    "konst[0].r", "konst[1].r", "konst[2].r", "konst[3].r",
    "konst[0].g", "konst[1].g", "konst[2].g", "konst[3].g",
    "konst[0].b", "konst[1].b", "konst[2].b", "konst[3].b",
    "konst[0].a", "konst[1].a", "konst[2].a", "konst[3].a",
};
static const char* kRas[8] = {
    "int4(round(i.col0 * 255.0))", "int4(round(i.col1 * 255.0))", "int4(0,0,0,0)", "int4(0,0,0,0)", "int4(0,0,0,0)",
    "(int4(1,1,1,1) * alphabump)", "(int4(1,1,1,1) * (alphabump | (alphabump >> 5)))", "int4(0,0,0,0)",
};
static const char* kSwz = "rgba";

static std::string TevRegular(const char* comp, uint32_t bias, uint32_t op, uint32_t scale)
{
    static const char* scaleL[4] = { "", " << 1", " << 2", "" };
    static const char* scaleR[4] = { "", "", "", " >> 1" };
    static const char* lerpBias[2] = { " + 128", " + 127" };
    static const char* biasT[4] = { "", " + 128", " - 128", "" };
    return std::format("(((tevin_d.{0}{1}){2}) {3} (((((tevin_a.{0} << 8) + (tevin_b.{0} - tevin_a.{0}) * (tevin_c.{0} + (tevin_c.{0} >> 7))){2}){4}) >> 8)){5}",
                       comp, biasT[bias], scaleL[scale], op ? '-' : '+', scale != 3 ? lerpBias[op] : "", scaleR[scale]);
}

int AlphaTestPretest(uint32_t alphaFunc)
{
    // Dolphin BPMemory.h AlphaTest::TestResult: 1 always passes, 0 always fails, -1 depends
    uint32_t c0 = alphaFunc & 7, c1 = (alphaFunc >> 3) & 7, logic = (alphaFunc >> 6) & 3;
    const uint32_t never = 0, always = 7;
    switch (logic)
    {
    case 0:   // and
        if (c0 == always && c1 == always) return 1;
        if (c0 == never || c1 == never) return 0;
        break;
    case 1:   // or
        if (c0 == always || c1 == always) return 1;
        if (c0 == never && c1 == never) return 0;
        break;
    case 2:   // xor
        if ((c0 == always && c1 == never) || (c0 == never && c1 == always)) return 1;
        if ((c0 == always && c1 == always) || (c0 == never && c1 == never)) return 0;
        break;
    default:  // xnor
        if ((c0 == always && c1 == never) || (c0 == never && c1 == always)) return 0;
        if ((c0 == always && c1 == always) || (c0 == never && c1 == never)) return 1;
        break;
    }
    return -1;
}

// Manual texture sampling (PSF_MANUAL_SAMPLING), Dolphin's PixelShaderGen with
// FastTextureSampling off and custom texture sizes: the texture's own size (an EFB copy at a
// higher resolution, a texture pack's) stands for the console's, and its texels are read and
// filtered as the console does: the LOD from the coarse derivatives in 1/16 levels, nearest or
// bilinear with 7-bit weights, mip levels blended in sixteenths, wrapping in texels.
static const char* kManualSampling = R"(
int4 readTex(uint m, int2 p, int lod)
{
    float4 r;
    int3 q = int3(p, lod);
    switch (m)
    {
    case 0: r = tex[0].Load(q); break;
    case 1: r = tex[1].Load(q); break;
    case 2: r = tex[2].Load(q); break;
    case 3: r = tex[3].Load(q); break;
    case 4: r = tex[4].Load(q); break;
    case 5: r = tex[5].Load(q); break;
    case 6: r = tex[6].Load(q); break;
    default: r = tex[7].Load(q); break;
    }
    return int4(round(r * 255.0));
}
// the texture's width, height and number of levels
int3 texSizeOf(uint m)
{
    uint w = 1, h = 1, n = 1;
    switch (m)
    {
    case 0: tex[0].GetDimensions(0, w, h, n); break;
    case 1: tex[1].GetDimensions(0, w, h, n); break;
    case 2: tex[2].GetDimensions(0, w, h, n); break;
    case 3: tex[3].GetDimensions(0, w, h, n); break;
    case 4: tex[4].GetDimensions(0, w, h, n); break;
    case 5: tex[5].GetDimensions(0, w, h, n); break;
    case 6: tex[6].GetDimensions(0, w, h, n); break;
    default: tex[7].GetDimensions(0, w, h, n); break;
    }
    return int3(w, h, n);
}
int4 readTexLinear(uint m, uint2 a, uint2 b, int lod, int2 f)
{
    int4 r = readTex(m, int2(a.x, a.y), lod) * (128 - f.x) * (128 - f.y) +
             readTex(m, int2(b.x, a.y), lod) * f.x * (128 - f.y) +
             readTex(m, int2(a.x, b.y), lod) * (128 - f.x) * f.y +
             readTex(m, int2(b.x, b.y), lod) * f.x * f.y;
    return r >> 14;
}
// a % d that is never negative (% of a negative number is undefined in HLSL and GLSL)
int SafeModulo(int a, int d)
{
    return a >= 0 ? a % d : (d - 1) - (~a % d);
}
// 0 clamp (and the invalid 3, which clamps on the console), 1 repeat, 2 mirror
uint WrapCoord(int c, uint wrap, int size)
{
    size = max(size, 1);
    if (wrap == 1u) return uint(SafeModulo(c, size));
    if (wrap == 2u)
    {
        if (SafeModulo(c, 2 * size) >= size) c = ~c;
        return uint(SafeModulo(c, size));
    }
    return uint(clamp(c, 0, size - 1));
}
int4 sampleTex(uint m, int2 uv)
{
    uint mode = uint(texMode[m].x);
    uint wrapS = mode & 3u, wrapT = (mode >> 2) & 3u;
    bool magLinear = (mode & 16u) != 0u, mipLinear = (mode & 32u) != 0u;
    bool minLinear = (mode & 64u) != 0u, diagLod = (mode & 128u) != 0u;
    int lodBias = texMode[m].y, minLod = texMode[m].z, maxLod = texMode[m].w;
    int3 size = texSizeOf(m);
    int sizeS = size.x, sizeT = size.y;
    // (no LOD past the texture's last level; uv scaled to its size)
    maxLod = min(maxLod, (size.z - 1) << 4);
    uv.x = (uv.x * sizeS) / max(texDim[m].x, 1);
    uv.y = (uv.y * sizeT) / max(texDim[m].y, 1);
    float2 dx = abs(ddx_coarse(float2(uv)));
    float2 dy = abs(ddy_coarse(float2(uv)));
    float2 d = diagLod ? dx + dy : max(dx, dy);
    float maxDelta = max(d.x / 128.0, d.y / 128.0);
    // (no change at all: the least LOD, as hardware tests show)
    int lod = maxDelta == 0.0 ? minLod : int(floor(log2(maxDelta) * 16.0)) + lodBias;
    bool linear = lod > 0 ? minLinear : magLinear;
    lod = clamp(lod, minLod, maxLod);
    int baseLod = lod >> 4;
    int fracLod = lod & 15;
    if (!mipLinear && fracLod >= 8) baseLod++;   // the nearest level when not blending them
    int4 result;
    if (linear)
    {
        uint2 a = uint2(WrapCoord(((uv.x >> baseLod) - 64) >> 7, wrapS, sizeS >> baseLod),
                        WrapCoord(((uv.y >> baseLod) - 64) >> 7, wrapT, sizeT >> baseLod));
        uint2 b = uint2(WrapCoord(((uv.x >> baseLod) + 64) >> 7, wrapS, sizeS >> baseLod),
                        WrapCoord(((uv.y >> baseLod) + 64) >> 7, wrapT, sizeT >> baseLod));
        int2 f = int2(((uv.x >> baseLod) - 64) & 0x7f, ((uv.y >> baseLod) - 64) & 0x7f);
        result = readTexLinear(m, a, b, baseLod, f);
        if (fracLod != 0 && mipLinear)
        {
            int l = baseLod + 1;
            a = uint2(WrapCoord(((uv.x >> l) - 64) >> 7, wrapS, sizeS >> l), WrapCoord(((uv.y >> l) - 64) >> 7, wrapT, sizeT >> l));
            b = uint2(WrapCoord(((uv.x >> l) + 64) >> 7, wrapS, sizeS >> l), WrapCoord(((uv.y >> l) + 64) >> 7, wrapT, sizeT >> l));
            f = int2(((uv.x >> l) - 64) & 0x7f, ((uv.y >> l) - 64) & 0x7f);
            result = (result * (16 - fracLod) + readTexLinear(m, a, b, l, f) * fracLod) >> 4;
        }
    }
    else
    {
        uint2 t = uint2(WrapCoord(uv.x >> (7 + baseLod), wrapS, sizeS >> baseLod),
                        WrapCoord(uv.y >> (7 + baseLod), wrapT, sizeT >> baseLod));
        result = readTex(m, int2(t), baseLod);
        if (fracLod != 0 && mipLinear)
        {
            int l = baseLod + 1;
            t = uint2(WrapCoord(uv.x >> (7 + l), wrapS, sizeS >> l), WrapCoord(uv.y >> (7 + l), wrapT, sizeT >> l));
            result = (result * (16 - fracLod) + readTex(m, int2(t), l) * fracLod) >> 4;
        }
    }
    return result;
}
)";

std::string GeneratePixelShader(const PSKey& k)
{
    std::string s;
    W(s, R"(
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
)");
    // (per-pixel lighting's constants: only declared when used, so the other shaders' code,
    // named by its hash in the shader cache, is what it was)
    // (manual sampling's come after them, so they are declared then too)
    const bool manual = (k.flags & PSF_MANUAL_SAMPLING) != 0;
    if ((k.flags & PSF_PIXEL_LIGHTING) || manual) W(s, "\tuint4 lightChan;\n\tint4 lightMat[4];\n\tuint4 lightMisc;\n");
    if (manual) W(s, "\tint4 texMode[8];\n");
    W(s, R"(};
Texture2D tex[8] : register(t0);
SamplerState samp[8] : register(s0);
int idot(int3 a, int3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
int idot(int4 a, int4 b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
)");
    if (manual) W(s, kManualSampling);
    else W(s, R"(int4 sampleTex(uint m, int2 uv)
{
    // (+0.5: half of the hardware's 1/128 texel step, so a coordinate on a texel's left or
    // top edge (a whole texel, uv = 128k) stays inside texel k. Hardware takes texel uv >> 7
    // exactly; the host divides in floats and may land a hair short of k, then snaps it down
    // to texel k - 1. Movies that remap linear planes into tiled textures through indirect
    // tables (Need for Speed: Nitro) sample every texel at its edge, and the miss there is the
    // last column of the tile before: a stripe at column 0 of every 8-texel tile.)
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
)");
    bool pixelLighting = k.flags & PSF_PIXEL_LIGHTING;
    if (pixelLighting) W(s, PixelLightingHLSL());
    // (anti-aliasing: each input centroid or per sample, g_interpModifier)
    const char* q = g_interpModifier;
    W(s, std::format("struct PSIn\n{{\n\tfloat4 pos : SV_Position;\n\t{0}float4 col0 : COLOR0;\n\t{0}float4 col1 : COLOR1;\n\t{0}float4 clipPos : TEXCOORD8;\n", q));
    if (pixelLighting) W(s, std::format("\t{0}float3 normal : TEXCOORD9;\n\t{0}float3 viewPos : TEXCOORD10;\n", q));   // (as VSOut)
    for (uint32_t i = 0; i < k.numTexGens; i++) W(s, std::format("\t{1}float3 tex{0} : TEXCOORD{0};\n", i, q));
    W(s, "};\n");
    // (PSF_UINT_OUT: the colour as integers, for a logic op on an integer target)
    W(s, std::format("struct PSOut\n{{\n\t{} col : SV_Target0;\n\tfloat4 col1 : SV_Target1;\n",
                     (k.flags & PSF_UINT_OUT) ? "uint4" : "float4"));
    if (k.perPixelDepth) W(s, "\tfloat depth : SV_Depth;\n");
    W(s, "};\n");

    // Depth test before texturing (PE z compare location, "zcomploc"): the depth is tested and
    // written before the shader runs, so a pixel the alpha test throws away still writes its
    // depth, as on the console (Dolphin: EmulatedZ::ForcedEarly, FORCE_EARLY_Z). Not with a
    // shader-written depth, which the hardware can't test first.
    bool earlyZ = (k.flags & PSF_EARLY_Z) && !k.perPixelDepth;
    if (earlyZ) W(s, "[earlydepthstencil]\n");
    W(s, "PSOut main(PSIn i)\n{\n\tPSOut o;\n");
    // the rasterized colours lit here (Dolphin: dolphin_calculate_lighting_chn0/1 on col0/col1)
    if (pixelLighting) W(s, "\tPixelLighting(i.col0, i.col1, i.normal, i.viewPos);\n");
    W(s, "\tint4 c0 = colors[1], c1 = colors[2], c2 = colors[3], prev = colors[0];\n");
    // (rawtextemp: the last texture sampled, before its swap table: the z texture reads it)
    W(s, "\tint4 rastemp = int4(0,0,0,0), textemp = int4(0,0,0,0), rawtextemp = int4(0,0,0,0), konsttemp = int4(0,0,0,0);\n");
    W(s, "\tint alphabump = 0;\n\tint3 tevcoord = int3(0,0,0);\n\tint2 wrappedcoord = int2(0,0);\n");
    W(s, "\tint4 tevin_a, tevin_b, tevin_c, tevin_d;\n");

    // fixed-point texcoords (7 fractional bits, in texels)
    for (uint32_t t = 0; t < k.numTexGens; t++)
    {
        W(s, std::format("\tfloat2 uvf{0} = (i.tex{0}.z == 0.0) ? i.tex{0}.xy : i.tex{0}.xy / i.tex{0}.z;\n", t));
        // texel coordinates: the coordinate times its rasterizer scale (texDim[coord].zw, the
        // SU_SSIZE/SU_TSIZE registers), as Dolphin's PixelShaderGen does with I_TEXDIMS[n].zw.
        // The SDK sets that scale to the size of the texture the coordinate is used with
        // (normalized coordinates), unless a game sets it by hand (GXSetTexCoordScaleManually):
        // Star Fox Assault's font gives its coordinates in texels with a scale of 1. (Before,
        // this used the size of the first texture a TEV stage reads with the coordinate.)
        W(s, std::format("\tint2 fixpoint_uv{0} = int2(uvf{0} * float2(texDim[{0}].zw) * 128.0);\n", t));
    }

    // indirect stages
    for (uint32_t is = 0; is < k.numIndStages; is++)
    {
        uint32_t map = (k.indOrder >> (6 * is)) & 7;
        uint32_t coord = (k.indOrder >> (6 * is + 3)) & 7;
        // a coordinate past the number of texgens reads texgen 0, as on the console (Dolphin's
        // PixelShaderGen: the Mario portrait in Luigi's Mansion, which forgets to set two texgens)
        if (coord >= k.numTexGens) coord = 0;
        if (coord < k.numTexGens)
        {
            W(s, std::format("\tint2 indcoord{0} = fixpoint_uv{1} >> indScale[{0}].xy;\n", is, coord));
            W(s, std::format("\tint3 iindtex{0} = sampleTex({1}, indcoord{0}).abg;\n", is, map));
        }
        else
            W(s, std::format("\tint3 iindtex{0} = int3(0,0,0);\n", is));
    }

    for (uint32_t n = 0; n < k.numTevStages; n++)
    {
        uint32_t ord = (k.tevOrder[n / 2] >> ((n & 1) * 12)) & 0xFFF;
        uint32_t texmap = ord & 7, texcoord = (ord >> 3) & 7, texEnable = (ord >> 6) & 1, chan = (ord >> 7) & 7;
        bool hasCoord = texcoord < k.numTexGens;
        if (!hasCoord) texcoord = 0;
        uint32_t ind = k.tevInd[n];
        uint32_t bt = ind & 3, fmt = (ind >> 2) & 3, bias = (ind >> 4) & 7, bs = (ind >> 7) & 3, mid = (ind >> 9) & 15;
        uint32_t sw = (ind >> 13) & 7, tw = (ind >> 16) & 7, fb = (ind >> 20) & 1;
        W(s, std::format("\t// stage {}\n", n));
        bool hasInd = bt < k.numIndStages;
        if (hasInd && bs != 0)
        {
            static const char* sel[4] = { "", "x", "y", "z" };
            static const char shift[4] = { '0', '5', '4', '3' };
            W(s, std::format("\talphabump = (iindtex{}.{} << {}) & 248;\n", bt, sel[bs], shift[fmt]));
        }
        if (hasInd && (mid & 3) != 0 && k.numTexGens > 0)
        {
            static const char fshift[4] = { '0', '3', '4', '5' };
            W(s, std::format("\tint3 iindtevcrd{0} = iindtex{1} >> {2};\n", n, bt, fshift[fmt]));
            static const char* bfield[8] = { "", "x", "y", "xy", "z", "xz", "yz", "xyz" };
            const char* badd = fmt == 0 ? "-128" : "1";
            if (bias)
                W(s, std::format("\tiindtevcrd{}.{} += {};\n", n, bfield[bias], badd));
            uint32_t mtxIdx = 2 * ((mid & 3) - 1);
            uint32_t mtxId = mid >> 2;   // 0 = indirect matrix, 1 = S, 2 = T
            if (mtxId == 0)
                W(s, std::format("\tint2 indtevtrans{0} = int2(idot(indMtx[{1}].xyz, iindtevcrd{0}), idot(indMtx[{2}].xyz, iindtevcrd{0})) >> 3;\n", n, mtxIdx, mtxIdx + 1));
            else if (mtxId == 1)
                W(s, std::format("\tint2 indtevtrans{0} = int2(fixpoint_uv{1} * iindtevcrd{0}.xx) >> 8;\n", n, texcoord));
            else
                W(s, std::format("\tint2 indtevtrans{0} = int2(fixpoint_uv{1} * iindtevcrd{0}.yy) >> 8;\n", n, texcoord));
            W(s, std::format("\tif (indMtx[{1}].w >= 0) indtevtrans{0} >>= indMtx[{1}].w; else indtevtrans{0} <<= (-indMtx[{1}].w);\n", n, mtxIdx));
        }
        else
            W(s, std::format("\tint2 indtevtrans{} = int2(0, 0);\n", n));

        if (k.numTexGens > 0)
        {
            static const char* wrapStart[5] = { "(256<<7)", "(128<<7)", "(64<<7)", "(32<<7)", "(16<<7)" };
            auto wrap = [&](uint32_t w, const char* c) {
                if (w == 0) W(s, std::format("\twrappedcoord.{0} = fixpoint_uv{1}.{0};\n", c, texcoord));
                else if (w >= 6) W(s, std::format("\twrappedcoord.{} = 0;\n", c));
                else W(s, std::format("\twrappedcoord.{0} = fixpoint_uv{1}.{0} & ({2} - 1);\n", c, texcoord, wrapStart[w - 1]));
            };
            wrap(sw, "x");
            wrap(tw, "y");
            W(s, std::format("\ttevcoord.xy {}= wrappedcoord + indtevtrans{};\n", fb ? "+" : "", n));
            W(s, "\ttevcoord.xy = (tevcoord.xy << 8) >> 8;\n");
        }

        uint32_t cc = k.colorComb[n], ac = k.alphaComb[n];
        uint32_t ca = (cc >> 12) & 15, cb = (cc >> 8) & 15, ccc = (cc >> 4) & 15, cd = cc & 15;
        uint32_t aa = (ac >> 13) & 7, ab = (ac >> 10) & 7, acc = (ac >> 7) & 7, ad = (ac >> 4) & 7;
        uint32_t rswap = ac & 3, tswap = (ac >> 2) & 3;
        auto swapStr = [&](uint32_t table) {
            uint32_t rg = k.ksel[table * 2], ba = k.ksel[table * 2 + 1];
            char str[5] = { kSwz[rg & 3], kSwz[(rg >> 2) & 3], kSwz[ba & 3], kSwz[(ba >> 2) & 3], 0 };
            return std::string(str);
        };
        bool usesRas = ca == 10 || ca == 11 || cb == 10 || cb == 11 || ccc == 10 || ccc == 11 || cd == 10 || cd == 11 ||
                       aa == 5 || ab == 5 || acc == 5 || ad == 5;
        if (usesRas)
            W(s, std::format("\trastemp = {}.{};\n", kRas[chan], swapStr(rswap)));
        if (texEnable && k.numTexGens > 0)
        {
            W(s, std::format("\trawtextemp = sampleTex({}, tevcoord.xy);\n", texmap));
            W(s, std::format("\ttextemp = rawtextemp.{};\n", swapStr(tswap)));
        }
        else if (k.numTexGens == 0)
            W(s, "\ttextemp = int4(0,0,0,0);\n");
        else
            W(s, "\ttextemp = int4(255,255,255,255);\n");
        bool usesK = ca == 14 || cb == 14 || ccc == 14 || cd == 14 || aa == 6 || ab == 6 || acc == 6 || ad == 6;
        if (usesK)
        {
            uint32_t ks = k.ksel[n / 2];
            uint32_t kc = (n & 1) ? (ks >> 14) & 31 : (ks >> 4) & 31;
            uint32_t ka = (n & 1) ? (ks >> 19) & 31 : (ks >> 9) & 31;
            W(s, std::format("\tkonsttemp = int4({}, {});\n", kKC[kc], kKA[ka]));
        }
        // Qualcomm's Android drivers miscompile a stage whose color input A or B is the constant
        // zero (int3(0,0,0)), giving wrong colors (Kirby Air Ride's opening movie came out
        // green). As Dolphin does (PixelShaderGen.cpp, DriverDetails BUG_BROKEN_TEV_COLOR_ZERO),
        // that zero is read from a uniform instead, which the compiler can't fold away.
#ifdef __ANDROID__
        const char* colorA = ca == 15 ? "zero.rgb" : kColorIn[ca];
        const char* colorB = cb == 15 ? "zero.rgb" : kColorIn[cb];
#else
        const char* colorA = kColorIn[ca];
        const char* colorB = kColorIn[cb];
#endif
        if (g_gxScalarTevMask)
        {
            // ARM Mali (g_gxScalarTevMask): each input masked by itself, as Dolphin's
            // PixelShaderGen WriteStage with BUG_BROKEN_VECTOR_BITWISE_AND; the same values
            W(s, std::format("\ttevin_a = int4({} & 255, {} & 255);\n", colorA, kAlphaIn[aa]));
            W(s, std::format("\ttevin_b = int4({} & 255, {} & 255);\n", colorB, kAlphaIn[ab]));
            W(s, std::format("\ttevin_c = int4({} & 255, {} & 255);\n", kColorIn[ccc], kAlphaIn[acc]));
        }
        else
        {
            W(s, std::format("\ttevin_a = int4({}, {}) & int4(255,255,255,255);\n", colorA, kAlphaIn[aa]));
            W(s, std::format("\ttevin_b = int4({}, {}) & int4(255,255,255,255);\n", colorB, kAlphaIn[ab]));
            W(s, std::format("\ttevin_c = int4({}, {}) & int4(255,255,255,255);\n", kColorIn[ccc], kAlphaIn[acc]));
        }
        W(s, std::format("\ttevin_d = int4({}, {});\n", kColorIn[cd], kAlphaIn[ad]));

        uint32_t cbias = (cc >> 16) & 3, cop = (cc >> 18) & 1, cclamp = (cc >> 19) & 1, cscale = (cc >> 20) & 3, cdest = (cc >> 22) & 3;
        uint32_t abias = (ac >> 16) & 3, aop = (ac >> 18) & 1, aclamp = (ac >> 19) & 1, ascale = (ac >> 20) & 3, adest = (ac >> 22) & 3;
        W(s, std::format("\t{}.rgb = clamp(", kOut[cdest]));
        if (cbias != 3)
            W(s, TevRegular("rgb", cbias, cop, cscale));
        else
        {
            static const char* gt[4] = {
                "((tevin_a.r > tevin_b.r) ? tevin_c.rgb : int3(0,0,0))",
                "((idot(tevin_a.rgb, int3(1,256,0)) > idot(tevin_b.rgb, int3(1,256,0))) ? tevin_c.rgb : int3(0,0,0))",
                "((idot(tevin_a.rgb, int3(1,256,65536)) > idot(tevin_b.rgb, int3(1,256,65536))) ? tevin_c.rgb : int3(0,0,0))",
                "(max(sign(tevin_a.rgb - tevin_b.rgb), int3(0,0,0)) * tevin_c.rgb)" };
            static const char* eq[4] = {
                "((tevin_a.r == tevin_b.r) ? tevin_c.rgb : int3(0,0,0))",
                "((idot(tevin_a.rgb, int3(1,256,0)) == idot(tevin_b.rgb, int3(1,256,0))) ? tevin_c.rgb : int3(0,0,0))",
                "((idot(tevin_a.rgb, int3(1,256,65536)) == idot(tevin_b.rgb, int3(1,256,65536))) ? tevin_c.rgb : int3(0,0,0))",
                "((int3(1,1,1) - sign(abs(tevin_a.rgb - tevin_b.rgb))) * tevin_c.rgb)" };
            W(s, std::format("tevin_d.rgb + {}", cop ? eq[cscale] : gt[cscale]));
        }
        W(s, cclamp ? ", int3(0,0,0), int3(255,255,255));\n" : ", int3(-1024,-1024,-1024), int3(1023,1023,1023));\n");
        W(s, std::format("\t{}.a = clamp(", kOut[adest]));
        if (abias != 3)
            W(s, TevRegular("a", abias, aop, ascale));
        else
        {
            static const char* gt[4] = {
                "((tevin_a.r > tevin_b.r) ? tevin_c.a : 0)",
                "((idot(tevin_a.rgb, int3(1,256,0)) > idot(tevin_b.rgb, int3(1,256,0))) ? tevin_c.a : 0)",
                "((idot(tevin_a.rgb, int3(1,256,65536)) > idot(tevin_b.rgb, int3(1,256,65536))) ? tevin_c.a : 0)",
                "((tevin_a.a > tevin_b.a) ? tevin_c.a : 0)" };
            static const char* eq[4] = {
                "((tevin_a.r == tevin_b.r) ? tevin_c.a : 0)",
                "((idot(tevin_a.rgb, int3(1,256,0)) == idot(tevin_b.rgb, int3(1,256,0))) ? tevin_c.a : 0)",
                "((idot(tevin_a.rgb, int3(1,256,65536)) == idot(tevin_b.rgb, int3(1,256,65536))) ? tevin_c.a : 0)",
                "((tevin_a.a == tevin_b.a) ? tevin_c.a : 0)" };
            W(s, std::format("tevin_d.a + {}", aop ? eq[ascale] : gt[ascale]));
        }
        W(s, aclamp ? ", 0, 255);\n" : ", -1024, 1023);\n");
    }
    W(s, "\tprev = prev & 255;\n");

    // alpha test
    {
        uint32_t comp0 = k.alphaFunc & 7, comp1 = (k.alphaFunc >> 3) & 7, logic = (k.alphaFunc >> 6) & 3;
        static const char* f[8] = { "(false)", "(prev.a < {})", "(prev.a == {})", "(prev.a <= {})", "(prev.a > {})", "(prev.a != {})", "(prev.a >= {})", "(true)" };
        static const char* lg[4] = { " && ", " || ", " != ", " == " };
        int pretest = AlphaTestPretest(k.alphaFunc);
        // (always passes: nothing to test; always fails after an early depth test: the pixel
        // keeps its depth, and the blend state writes no colour, as Dolphin does)
        if (pretest != 1 && !(pretest == 0 && earlyZ))
        {
            std::string a0 = std::vformat(f[comp0], std::make_format_args("alphaRef.x"));
            std::string a1 = std::vformat(f[comp1], std::make_format_args("alphaRef.y"));
            W(s, std::format("\tif (!({}{}{})) discard;\n", a0, lg[logic], a1));
        }
    }
    W(s, "\tif (prev.a == 1) prev.a = 0;\n");

    // depth: with z freeze, the plane of the last triangle drawn without it (Dolphin:
    // VertexManagerBase::CalculateZSlope; rawpos in EFB pixels)
    if (k.flags & PSF_ZFREEZE)
        W(s, "\tfloat2 screenpos = i.pos.xy * efbScale.xy;\n"
             "\tint zCoord = int(zSlope.z + zSlope.x * screenpos.x + zSlope.y * screenpos.y);\n");
    else
        W(s, "\tint zCoord = int(depthParams.x) + int((i.clipPos.z / i.clipPos.w) * depthParams.y);\n");
    W(s, "\tzCoord = clamp(zCoord, 0, 16777215);\n");   // decimal: a hex literal makes HLSL pick the unsigned clamp
    uint32_t zop = (k.zTexType >> 2) & 3;
    if (zop != 0 && k.numTevStages > 0)
    {
        W(s, std::format("\tzCoord = idot(zBias[0], rawtextemp) + zBias[1].w {};\n", zop == 1 ? "+ zCoord" : ""));
        W(s, "\tzCoord = zCoord & 0xFFFFFF;\n");
    }
    if (k.perPixelDepth) W(s, "\to.depth = float(zCoord) / 16777216.0;\n");

    // dithering of an RGBA6 EFB: Flipper's 2x2 Bayer matrix (Dolphin PixelShaderGen)
    if (k.flags & PSF_DITHER)
        W(s, "\tint2 dither = int2(i.pos.xy) & 1;\n"
             "\tprev.rgb = (prev.rgb - (prev.rgb >> 6)) + (dither.x ^ dither.y) * 2 + dither.y;\n");

    // fog
    uint32_t fsel = k.fogType & 7, fproj = (k.fogType >> 3) & 1, frange = (k.fogType >> 4) & 1;
    if (fsel >= 2)
    {
        if (fproj == 0)
            W(s, "\tfloat ze = (fogF.x * 16777216.0) / float(fogI.y - (zCoord >> fogI.w));\n");
        else
            W(s, "\tfloat ze = fogF.x * float(zCoord) / 16777216.0;\n");
        if (frange)
        {
            W(s, "\tfloat offset = (2.0 * (i.pos.x / fogF.w)) - 1.0 - fogF.z;\n"
                 "\tfloat floatindex = clamp(9.0 - abs(offset) * 9.0, 0.0, 9.0);\n"
                 "\tuint indexlower = uint(floatindex); uint indexupper = indexlower + 1u;\n"
                 "\tfloat klower = fogRange[indexlower >> 2u][indexlower & 3u];\n"
                 "\tfloat kupper = fogRange[indexupper >> 2u][indexupper & 3u];\n"
                 "\tfloat kk = lerp(klower, kupper, frac(floatindex));\n"
                 "\tze *= sqrt(offset * offset + kk * kk) / kk;\n");
        }
        W(s, "\tfloat fog = clamp(ze - fogF.y, 0.0, 1.0);\n");
        switch (fsel)
        {
        case 4: W(s, "\tfog = 1.0 - exp2(-8.0 * fog);\n"); break;
        case 5: W(s, "\tfog = 1.0 - exp2(-8.0 * fog * fog);\n"); break;
        case 6: W(s, "\tfog = exp2(-8.0 * (1.0 - fog));\n"); break;
        case 7: W(s, "\tfog = 1.0 - fog; fog = exp2(-8.0 * fog * fog);\n"); break;
        }
        W(s, "\tint ifog = int(round(fog * 256.0));\n");
        W(s, "\tprev.rgb = (prev.rgb * (256 - ifog) + fogColor.rgb * ifog) >> 8;\n");
    }

    // a logic op the blend state can only approximate: the shader's part (Dolphin
    // WriteLogicOpBlend; BlendingState::ApproximateLogicOpWithBlending for the blend's)
    if (k.flags & PSF_LOGIC_HELP)
    {
        switch ((k.flags >> PSF_LOGIC_SHIFT) & 15)
        {
        case 0: case 5: W(s, "\tprev = int4(0, 0, 0, 0);\n"); break;          // clear, no-op
        case 12: W(s, "\tprev ^= 255;\n"); break;                           // copy inverted
        case 15: case 10: W(s, "\tprev = int4(255, 255, 255, 255);\n"); break;   // set, invert
        default: break;
        }
    }

    bool rgba6 = k.pixelFormat == 1;
    if (k.flags & PSF_UINT_OUT)
    {
        // A logic op works on the bits the target holds, so the colour is written as the bytes
        // the EFB keeps (Dolphin WriteColor with uint_output). RGB8: the 8-bit values. RGBA6: our
        // EFB keeps each 6-bit value v as v / 63, in 8 bits v's bits with its top two repeated
        // below them, (v << 2) | (v >> 4) (the GPU's rounding of v / 63 differs in the lowest bit
        // for 10 of the 64 values; both read back as v). Every bitwise op keeps that pattern, so
        // AND, OR, XOR... of these bytes read back as the 6-bit result (checked for all pairs).
        // (Mario Kart Wii ORs its fog into the blue of an RGB8 EFB that then becomes RGBA6 alpha.)
        W(s, std::format("\tint4 outv = int4(prev.rgb, {});\n", k.dstAlphaEnable ? "alphaRef.z" : "prev.a"));
        if (rgba6) W(s, "\toutv = (outv & 0xFC) | (outv >> 6);\n");
        W(s, "\to.col = uint4(outv & 255);\n");
        W(s, "\to.col1 = float4(0.0, 0.0, 0.0, float(prev.a) / 255.0);\n");
        W(s, "\treturn o;\n}\n");
        return s;
    }
    if (rgba6) W(s, "\to.col.rgb = float3(prev.rgb >> 2) / 63.0;\n");
    else W(s, "\to.col.rgb = float3(prev.rgb) / 255.0;\n");
    if (k.dstAlphaEnable)
        W(s, rgba6 ? "\to.col.a = float(alphaRef.z >> 2) / 63.0;\n" : "\to.col.a = float(alphaRef.z) / 255.0;\n");
    else
        W(s, rgba6 ? "\to.col.a = float(prev.a >> 2) / 63.0;\n" : "\to.col.a = float(prev.a) / 255.0;\n");
    W(s, "\to.col1 = float4(0.0, 0.0, 0.0, float(prev.a) / 255.0);\n");
    W(s, "\treturn o;\n}\n");
    return s;
}
