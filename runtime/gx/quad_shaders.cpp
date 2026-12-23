// SPDX-License-Identifier: GPL-3.0-or-later
// The utility quad's shaders (quad_shaders.h). One text for HLSL and GLSL, with marks where they differ
// (shader_language.h ShaderText); HLSL gets every entry point at once, GLSL the one asked for, called
// by a main() written here.
#include "quad_shaders.h"
#include "gfx.h"
#include "native_shader.h"
#include "shader_language.h"

#include <cstring>

// The full-target quad and what is drawn with it: clears, EFB copies, blits, EFB pokes. The
// constant buffer is UtilCB's layout (renderer.cpp).
static const char* const kQuadText = R"(
@{cbuffer QuadConstants : register(b0)@|//@@CONSTANT_BLOCK@@@}
{
    float4 rect;     // the quad in clip space: left, top, right, bottom
    float4 uv;       // its texture coordinates, the same way
    float4 color;    // clears: the colour
    float4 params;   // x clear depth, y EFB scale (pokes), zw one native pixel in uv
    int4 iparams;    // x copy format (16: display copy), y YUV, z depth source, w half size
    uint4 filt;      // copy filter weights: row above, this row, row below; w the EFB has alpha
    float4 copyp;    // x/y the top and bottom rows the filter reads, z one row, w 1/gamma
};

struct QuadOut
{
    @{float4 pos : SV_Position;@|float4 pos;@}
    @{float2 tc : TEXCOORD0;@|float2 tc;@}
};

// four vertices from the vertex index: bit 0 right, bit 1 bottom
@{QuadOut vsmain(uint id : SV_VertexID)@|QuadOut vsmain(uint id)@}
{
    float fx = @{(id & 1) ?@|(id & 1u) != 0u ?@} 1.0 : 0.0;
    float fy = @{(id & 2) ?@|(id & 2u) != 0u ?@} 1.0 : 0.0;
    QuadOut o;
    o.pos = float4(lerp(rect.x, rect.z, fx), lerp(rect.y, rect.w, fy), params.x, 1.0);
    o.tc = float2(lerp(uv.x, uv.z, fx), lerp(uv.y, uv.w, fy));
    return o;
}

float4 psclear(QuadOut i)@{ : SV_Target@|@}
{
    return color;
}

// inputs every back end binds: colour source, depth source, and the one sampler
@{Texture2D<float4> src : register(t0);
Texture2D<float> srcDepth : register(t1);
SamplerState samp : register(s0);@|//@@TEXTURES@@@}

// The frame-buffer row rowOffset rows from texCoord's, for the copy filter, as 0-255 integers
int4 CopyRow(float2 texCoord, int rowOffset)
{
    float rowCoordinate = clamp(texCoord.y + float(rowOffset) * copyp.z, copyp.x, copyp.y);
    float4 colour;
    if (iparams.w != 0)
    {
        // half-size copy: box of four reads a quarter native pixel around the point
        float2 halfStep = params.zw * 0.25;
        colour = @{src.SampleLevel(samp, @|textureLod(SOURCE, @}float2(texCoord.x - halfStep.x, rowCoordinate - halfStep.y)@{, 0)@|, 0.0)@};
        colour = colour + @{src.SampleLevel(samp, @|textureLod(SOURCE, @}float2(texCoord.x + halfStep.x, rowCoordinate - halfStep.y)@{, 0)@|, 0.0)@};
        colour = colour + @{src.SampleLevel(samp, @|textureLod(SOURCE, @}float2(texCoord.x - halfStep.x, rowCoordinate + halfStep.y)@{, 0)@|, 0.0)@};
        colour = colour + @{src.SampleLevel(samp, @|textureLod(SOURCE, @}float2(texCoord.x + halfStep.x, rowCoordinate + halfStep.y)@{, 0)@|, 0.0)@};
        colour = colour * 0.25;
    }
    else
    {
        colour = @{src.SampleLevel(samp, @|textureLod(SOURCE, @}float2(texCoord.x, rowCoordinate)@{, 0)@|, 0.0)@};
    }
    return int4(colour * 255.0 + 0.5);
}

// EFB pokes: the native pixel under this one
int2 PokePixel(float4 pos)
{
    return int2(pos.xy / params.y);
}

// colour pokes: where the mask (t1) is set
float4 pspokecolor(QuadOut i)@{ : SV_Target@|@}
{
    int2 p = PokePixel(i.pos);
    if (@{srcDepth.Load(int3(p, 0))@|texelFetch(SOURCE_DEPTH, p, 0).r@} < 0.5) discard;
    return @{src.Load(int3(p, 0))@|texelFetch(SOURCE, p, 0)@};
}

// depth pokes: the 24-bit depth in r (high), g, b; a marks a poked pixel
struct PokeDepthOut
{
    @{float4 col : SV_Target;@|float4 col;@}
    @{float depth : SV_Depth;@|float depth;@}
};
PokeDepthOut pspokedepth(QuadOut i)
{
    int2 p = PokePixel(i.pos);
    float4 c = @{src.Load(int3(p, 0))@|texelFetch(SOURCE, p, 0)@};
    if (c.a < 0.5) discard;
    uint r = uint(round(c.r * 255.0)), g = uint(round(c.g * 255.0)), b = uint(round(c.b * 255.0));
    PokeDepthOut o;
    o.col = float4(0.0, 0.0, 0.0, 0.0);
    o.depth = float((r << 16) | (g << 8) | b) / 16777216.0;
    return o;
}
)";
// The EFB's pixels read as another format when the game changes it (Dolphin's
// FramebufferShaderGen::GenerateFormatConversionShader). RGBA6 is kept as x / 63 per channel,
// so RGB8 <-> RGBA6 move the same 24 bits between the two layouts; the 565 cases need nothing.
// (Also in the multisampled EFB's shaders, kQuadMultisampledText.)
static const char* const kReinterpretText = R"(
// (One return, of one select expression: an early "if (...) return" is compiled into a "returned"
// flag that NVIDIA's OpenGL driver does not always honour; see konstColor in ubershader.cpp, W3.
// Both conversions are computed and the unused one is thrown away.)
float4 ReinterpColor(float4 v)
{
    // RGB8 -> RGBA6
    int4 s8 = int4(round(v * 255.0));
    int4 d6 = int4(s8.r >> 2, ((s8.r & 3) << 4) | (s8.g >> 4), ((s8.g & 15) << 2) | (s8.b >> 6), s8.b & 63);
    // RGBA6 -> RGB8
    int4 s6 = int4(round(v * 63.0));
    int4 d8 = int4((s6.r << 2) | (s6.g >> 4), ((s6.g & 15) << 4) | (s6.b >> 2), ((s6.b & 3) << 6) | s6.a, 255);
    return iparams.x == 0 ? float4(d6) / 63.0 : iparams.x == 1 ? float4(d8) / 255.0 : v;
}
)";
// After kReinterpretText: the blit, the format change and the EFB copy (Dolphin's
// TextureConverterShaderGen: the copy filter, gamma, YUV and each copy format's precision)
static const char* const kQuadCopyText = R"(
// a texture drawn as it is (stereo halves, the GBA screens)
float4 psblit(QuadOut i)@{ : SV_Target@|@}
{
    return @{src.Sample(samp, i.tc)@|texture(SOURCE, i.tc)@};
}

// the EFB read as another pixel format
float4 psreinterp(QuadOut i)@{ : SV_Target@|@}
{
    return ReinterpColor(@{src.Load(int3(int2(i.pos.xy), 0))@|texelFetch(SOURCE, int2(i.pos.xy), 0)@});
}

// An EFB copy (iparams.x the copy format, 16 the display copy).
// One return at the end, of a value picked by a select chain, never an early "if (...) return"
// followed by more code: an early return is compiled into a "returned" flag that NVIDIA's OpenGL
// driver does not always honour (W3, see konstColor in ubershader.cpp). The depth copy and the
// colour copy are two branches that each set `result` (they are not both computed: each reads a
// different source texture, and only the one the copy uses is bound).
float4 pscopy(QuadOut i)@{ : SV_Target@|@}
{
    int fmt = iparams.x;
    float4 result;
    if (iparams.z != 0)
    {
        // depth: 24 bits split into bytes
        float d = @{saturate(srcDepth.SampleLevel(samp, i.tc, 0))@|clampFloat(textureLod(SOURCE_DEPTH, i.tc, 0.0).r, 0.0, 1.0)@};
        uint z = uint(d * 16777215.0);
        float hi = float((z >> 16) & 255) / 255.0;
        float mid = float((z >> 8) & 255) / 255.0;
        float lo = float(z & 255) / 255.0;
        result = (fmt == 0 || fmt == 1 || fmt == 8) ? float4(hi, hi, hi, hi)
               : fmt == 9 ? float4(mid, mid, mid, mid)
               : fmt == 10 ? float4(lo, lo, lo, lo)
               : fmt == 3 ? float4(mid, mid, mid, hi)
               : (fmt == 11 || fmt == 12) ? float4(mid, lo, lo, mid)
               : float4(hi, mid, lo, 1.0);
    }
    else
    {
    // the copy filter: this row, and the rows above and below when they count
    int4 cur = CopyRow(i.tc, 0);
    int r = cur.r * int(filt.y), g = cur.g * int(filt.y), b = cur.b * int(filt.y);
    if (filt.x != 0 || filt.z != 0)
    {
        int4 up = CopyRow(i.tc, -1), down = CopyRow(i.tc, 1);
        r += up.r * int(filt.x) + down.r * int(filt.z);
        g += up.g * int(filt.x) + down.g * int(filt.z);
        b += up.b * int(filt.x) + down.b * int(filt.z);
    }
    r >>= 6;
    g >>= 6;
    b >>= 6;
    int a = filt.w != 0 ? cur.a : 255;
    // weights of 128 or more: the hardware's clamp wraps above 511
    if (filt.x + filt.y + filt.z >= 128)
    {
        r &= 511;
        g &= 511;
        b &= 511;
    }
    r = min(r, 255);
    g = min(g, 255);
    b = min(b, 255);
    // gamma
    if (copyp.w != 1.0)
    {
        r = int(round(255.0 * pow(float(r) / 255.0, copyp.w)));
        g = int(round(255.0 * pow(float(g) / 255.0, copyp.w)));
        b = int(round(255.0 * pow(float(b) / 255.0, copyp.w)));
    }
    // YUV (the hardware's integer constants, rounding half up)
    if (iparams.y != 0)
    {
        int y = 66 * r + 129 * g + 25 * b + 16 * 256;
        int u = -38 * r - 74 * g + 112 * b + 128 * 256;
        int v = 112 * r - 94 * g - 18 * b + 128 * 256;
        r = (y >> 8) + ((y >> 7) & 1);
        g = (u >> 8) + ((u >> 7) & 1);
        b = (v >> 8) + ((v >> 7) & 1);
    }
    // what the copy format keeps of each channel
    float fr = float(r) / 255.0, fg = float(g) / 255.0, fb = float(b) / 255.0, fa = float(a) / 255.0;
    float r4 = float(r & 0xF0) / 240.0, a4 = float(a & 0xF0) / 240.0;
    result = fmt == 0 ? float4(r4, r4, r4, r4)                       // R4
           : (fmt == 1 || fmt == 8) ? float4(fr, fr, fr, fr)         // R8
           : fmt == 2 ? float4(r4, r4, r4, a4)                       // RA4
           : fmt == 3 ? float4(fr, fr, fr, fa)                       // RA8
           : fmt == 4 ? float4(float(r & 0xF8) / 248.0, float(g & 0xFC) / 252.0, float(b & 0xF8) / 248.0, 1.0)   // RGB565
           : fmt == 5 ? float4(float(r & 0xF8) / 248.0, float(g & 0xF8) / 248.0, float(b & 0xF8) / 248.0, float(a & 0xE0) / 224.0)   // RGB5A3
           : fmt == 7 ? float4(fa, fa, fa, fa)                       // A8
           : fmt == 9 ? float4(fg, fg, fg, fg)                       // G8
           : fmt == 10 ? float4(fb, fb, fb, fb)                      // B8
           : fmt == 11 ? float4(fr, fr, fr, fg)                      // RG8
           : fmt == 12 ? float4(fg, fg, fg, fb)                      // GB8
           : fmt == 16 ? float4(fr, fg, fb, 1.0)                     // the display copy
           : float4(fr, fg, fb, fa);                                 // RGBA8 and the rest
    }
    return result;
}
)";

// The multisampled EFB's own (MSAA, Dolphin's FramebufferShaderGen with samples > 1), with
// SAMPLES defined before it. One entry each (their t0 are different kinds of texture).
// psreinterpms: the format change once per sample (SV_SampleIndex runs the shader per sample:
// Dolphin's GenerateFormatConversionShader with "sample" input), so the bits a game stores in
// the EFB stay exact at triangle edges too.
// psresolvedepth: the EFB depth with one value per pixel, for copies and peeks: the farthest of
// its samples (Dolphin's GenerateResolveDepthPixelShader takes the minimum, on its reversed
// depth, where far is small; here far is 1).
static const char* const kQuadMultisampledText = R"(
@{cbuffer QuadConstants : register(b0)@|//@@CONSTANT_BLOCK@@@}
{
    float4 rect;
    float4 uv;
    float4 color;
    float4 params;
    int4 iparams;
    uint4 filt;
    float4 copyp;
};

struct QuadOut
{
    @{float4 pos : SV_Position;@|float4 pos;@}
    @{float2 tc : TEXCOORD0;@|float2 tc;@}
};

#ifdef REINTERP
@{Texture2DMS<float4, SAMPLES> srcMS : register(t0);@|//@@TEXTURES@@@}
float4 psreinterpms(QuadOut i, uint s@{ : SV_SampleIndex@|@})@{ : SV_Target@|@}
{
    return ReinterpColor(@{srcMS.Load(int2(i.pos.xy), s)@|texelFetch(SOURCE, int2(i.pos.xy), int(s))@});
}
#else
@{Texture2DMS<float, SAMPLES> depthMS : register(t0);@|//@@TEXTURES@@@}
float psresolvedepth(QuadOut i)@{ : SV_Target@|@}
{
    float d = 0.0;
    for (int s = 0; s < SAMPLES; s++) d = max(d, @{depthMS.Load(int2(i.pos.xy), s)@|texelFetch(SOURCE, int2(i.pos.xy), s).r@});
    return d;
}
#endif
)";

namespace
{
void Fill(std::string& text, const char* placeholder, const std::string& with)
{
    const size_t at = text.find(placeholder);
    if (at != std::string::npos) text.replace(at, std::strlen(placeholder), with);
}

// The textures the quad's shaders read, under the names the text uses. Both are read with sampler 0,
// as the HLSL has one sampler.
std::string GlslSources(bool multisampled)
{
    if (g_shaderLanguage == ShaderLanguage::GlslOpenGL)
        return multisampled ? "layout(binding = 0) uniform sampler2DMS SOURCE;\n"
                            : "layout(binding = 0) uniform sampler2D SOURCE;\nlayout(binding = 1) uniform sampler2D SOURCE_DEPTH;\n";
    std::string text = "layout(set = 0, binding = 11) uniform sampler samp;\n";
    if (multisampled)
        return text + "layout(set = 0, binding = 3) uniform texture2DMS srcMS;\n#define SOURCE sampler2DMS(srcMS, samp)\n";
    return text + "layout(set = 0, binding = 3) uniform texture2D src;\nlayout(set = 0, binding = 4) uniform texture2D srcDepth;\n"
                  "#define SOURCE sampler2D(src, samp)\n#define SOURCE_DEPTH sampler2D(srcDepth, samp)\n";
}

std::string GlslMain(const std::string& entry)
{
    if (entry == "vsmain")   // (gl_VertexIndex is Vulkan's name for gl_VertexID)
        return std::string("out gl_PerVertex\n{\n    float4 gl_Position;\n};\nlayout(location = 0) out float2 outTexCoord;\n"
                           "void main()\n{\n    QuadOut o = vsmain(uint(") +
               (g_shaderLanguage == ShaderLanguage::GlslVulkan ? "gl_VertexIndex" : "gl_VertexID") +
               "));\n    gl_Position = o.pos;\n    outTexCoord = o.tc;\n}\n";
    std::string text = "layout(location = 0) in float2 inTexCoord;\n";
    if (entry == "pspokedepth")
        return text + "layout(location = 0) out float4 outColor;\nvoid main()\n{\n    PokeDepthOut o = pspokedepth(QuadOut(gl_FragCoord, inTexCoord));\n"
                      "    outColor = o.col;\n    gl_FragDepth = o.depth;\n}\n";
    text += entry == "psresolvedepth" ? "layout(location = 0) out float outColor;\n" : "layout(location = 0) out float4 outColor;\n";
    return text + "void main() { outColor = " + entry + "(QuadOut(gl_FragCoord, inTexCoord)" +
           (entry == "psreinterpms" ? ", uint(gl_SampleID)" : "") + "); }\n";
}
}   // namespace

std::string QuadShaderText(const char* entry, uint32_t samples)
{
    const bool vertexStage = std::strcmp(entry, "vsmain") == 0;
    std::string text;
    if (samples > 1)
    {
        const bool reinterpret = std::strcmp(entry, "psreinterpms") == 0;
        text = "#define SAMPLES " + std::to_string(samples) + "\n" + (reinterpret ? "#define REINTERP 1\n" : "");
        // (the format change's ReinterpColor reads the constants: after them)
        const std::string body = ShaderText(kQuadMultisampledText);
        const size_t at = body.find("#ifdef REINTERP");
        text += body.substr(0, at) + (reinterpret ? kReinterpretText : "") + body.substr(at);
    }
    else
        text = ShaderText(kQuadText) + kReinterpretText + ShaderText(kQuadCopyText);
    if (!ShaderIsGlsl()) return text;

    Fill(text, "//@@CONSTANT_BLOCK@@", GlslConstantBlock(vertexStage, "QuadConstants"));
    if (samples > 1)   // (one of its two #ifdef branches is left: both get the same textures)
        Fill(text, "//@@TEXTURES@@", GlslSources(true)), Fill(text, "//@@TEXTURES@@", GlslSources(true));
    else
    {
        // GLSL allows discard and gl_FragDepth in a pixel shader only: the vertex stage takes the part before them
        const size_t pixelPart = text.find("float4 psclear(");
        if (vertexStage) text.resize(pixelPart);
        else Fill(text, "//@@TEXTURES@@", GlslSources(false));
    }
    const uint32_t textures = vertexStage || std::strcmp(entry, "psclear") == 0 ? 0 : samples > 1 ? 1 : 3 | kNativeTexture1UsesSampler0;
    return GlslShader(vertexStage, 0, textures, false, text + GlslMain(entry));
}
