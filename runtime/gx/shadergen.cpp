// SPDX-License-Identifier: GPL-3.0-or-later
//
// GX shader generators (unit C3e, written from the C3e specification). Every register field of a
// key is decoded here in C++, so the HLSL a generator writes already has each per-key choice made:
// it holds no branches on GX state, only the arithmetic one state needs plus whatever depends on the
// vertex or the pixel.
//
// Two languages come out of the same generator (shader_language.h): HLSL, and GLSL when the backend
// takes its shaders natively. A "ShaderIsGlsl()" below is a place where they differ.
#include "shadergen.h"
#include "gfx.h"
#include "shader_language.h"
#include "vertex_loader.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

bool g_pixelLighting = false;
bool g_gxClipDistance = false;
bool g_gxScalarTevMask = false;
const char* g_interpModifier = "";

namespace
{

// ============================================================================ text assembly

// Collects generated text a line at a time from mixed pieces (text and numbers).
class ShaderTextBuilder
{
public:
    template <typename... Pieces>
    void addLine(const Pieces&... pieces)
    {
        (appendPiece(pieces), ...);
        assembledText.push_back('\n');
    }
    // Appends finished text as it is (it already ends its own lines).
    void addText(const std::string& finishedText) { assembledText += finishedText; }
    std::string finish() { return std::move(assembledText); }

private:
    void appendPiece(const char* piece) { assembledText += piece; }
    void appendPiece(const std::string& piece) { assembledText += piece; }
    void appendPiece(uint32_t number) { assembledText += std::to_string(number); }
    void appendPiece(int number) { assembledText += std::to_string(number); }

    std::string assembledText;
};

std::string hexadecimalLiteral(uint32_t word)
{
    char literalDigits[16];
    std::snprintf(literalDigits, sizeof(literalDigits), "0x%Xu", word);
    return literalDigits;
}

std::string indexedName(const char* nameStem, uint32_t index)
{
    return nameStem + std::to_string(index);
}

uint32_t bitField(uint32_t word, uint32_t lowestBit, uint32_t width)
{
    return (word >> lowestBit) & ((1u << width) - 1u);
}

// ============================================================================ helper selection
//
// A specialised shader carries only the helper functions it calls (C3e addendum 4, A7). Unused
// helpers never reach the compiled code, but Microsoft's compiler still reads and checks every one,
// and across thousands of shaders that time adds up. So the generators first write the shader's own
// code, then look in it for each helper's name and put in front only the helpers they find, plus
// the helpers those call.

// One helper function a generated shader may call.
struct HelperFunction
{
    const char* name;         // the HLSL name a call uses
    const char* definition;   // the function's text
    bool foundByName;         // false: one overload of a shared name; the caller asks for it itself
};

bool isIdentifierCharacter(char character)
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '_';
}

// True when `text` calls `functionName`: the name, straight after something that is not part of an
// identifier (so "pick4" does not match inside "ipick4"), followed by an opening bracket.
bool callsFunction(const std::string& text, const char* functionName)
{
    const std::string callStart = std::string(functionName) + "(";
    for (size_t at = text.find(callStart); at != std::string::npos; at = text.find(callStart, at + 1))
        if (at == 0 || !isIdentifierCharacter(text[at - 1])) return true;
    return false;
}

// The definitions of the helpers that `callingText` calls, directly or through another helper, in
// list order. The list puts every helper before the helpers that call it, so one pass from the end
// sees each caller before its callees. `requestedHelpers` has bit i set to take helper i even when
// no call names it (for an overload that a name search cannot tell apart from its sibling).
std::string helpersCalledBy(const std::string& callingText, const HelperFunction* helpers, size_t helperCount, uint32_t requestedHelpers)
{
    std::vector<bool> helperUsed(helperCount, false);
    for (size_t index = helperCount; index-- > 0;)
    {
        bool used = (requestedHelpers >> index) & 1u;
        if (helpers[index].foundByName) used = used || callsFunction(callingText, helpers[index].name);
        for (size_t caller = index + 1; caller < helperCount && !used; ++caller)
            used = helperUsed[caller] && callsFunction(helpers[caller].definition, helpers[index].name);
        helperUsed[index] = used;
    }
    std::string selectedText;
    for (size_t index = 0; index < helperCount; ++index)
        if (helperUsed[index]) selectedText += helpers[index].definition;
    return selectedText;
}

// Adreno drivers mishandle a literal zero TEV operand; Android builds read a zero constant instead.
#if defined(__ANDROID__)
constexpr bool kTevZeroFromConstant = true;
#else
constexpr bool kTevZeroFromConstant = false;
#endif

}   // namespace

// ============================================================================ small entry points

int AlphaTestPretest(uint32_t alphaFunc)
{
    const uint32_t comparison0 = bitField(alphaFunc, 0, 3);
    const uint32_t comparison1 = bitField(alphaFunc, 3, 3);
    const uint32_t logic = bitField(alphaFunc, 6, 2);
    const bool always0 = comparison0 == 7, always1 = comparison1 == 7;
    const bool never0 = comparison0 == 0, never1 = comparison1 == 0;
    switch (logic)
    {
    case 0:   // and
        if (always0 && always1) return 1;
        if (never0 || never1) return 0;
        break;
    case 1:   // or
        if (always0 || always1) return 1;
        if (never0 && never1) return 0;
        break;
    case 2:   // xor
        if ((always0 && never1) || (never0 && always1)) return 1;
        if ((always0 && always1) || (never0 && never1)) return 0;
        break;
    default:  // xnor
        if ((always0 && never1) || (never0 && always1)) return 0;
        if ((always0 && always1) || (never0 && never1)) return 1;
        break;
    }
    return -1;
}

std::string PixelLightingHLSL()
{
    // real loops for the lights (inlined copies made pixel shaders slow to compile)
    std::string lightingBlock;
    if (ShaderIsGlsl())   // (GLSL's loops are real loops as they are)
        lightingBlock = "#define LIGHT_LOOP\n" + GlslXfBuffer(false) + SHARED_XF_READ_HELPERS_GLSL;
    else
        lightingBlock = "#define LIGHT_LOOP [loop]\n"
                        "Buffer<float> xf : register(t8);\n" SHARED_XF_READ_HELPERS_HLSL;
    lightingBlock += ShaderText(kGxLightingHLSL);
    lightingBlock +=
        "\n"
        "void PixelLighting(inout float4 col0, inout float4 col1, float3 normal, float3 viewPos)\n"
        "{\n"
        "    float3 unitNormal = normalize(normal);\n"
        "    uint channelCount = lightMisc.x;\n"
        "    if (channelCount > 0u)\n"
        "        col0 = lighting(lightChan.x, lightChan.z, lightMat[2], lightMat[0], col0, viewPos, unitNormal);\n"
        "    else\n"
        "        col0 = float4(0.0, 0.0, 0.0, 0.0);\n"
        "    if (channelCount >= 2u)\n"
        "        col1 = lighting(lightChan.y, lightChan.w, lightMat[3], lightMat[1], col1, viewPos, unitNormal);\n"
        "    else\n"
        "        col1 = float4(0.0, 0.0, 0.0, 0.0);\n"
        "}\n";
    return lightingBlock;
}

namespace
{

// ============================================================================ pixel shader

// A key's texgen and indirect stage counts, limited to what the hardware has.
struct PixelCounts
{
    uint32_t texgenCount;
    uint32_t indirectStageCount;
};

// Texture reads with the console's own wrapping, LOD choice and filtering (integer texel fetches).
const char* const kManualSamplingHLSL =
    "int nonNegativeModulo(int dividend, int divisor)\n"
    "{\n"
    "    if (dividend >= 0) return dividend % divisor;\n"
    "    return (divisor - 1) - ((~dividend) % divisor);\n"
    "}\n"
    "int manualWrapCoordinate(int coordinate, uint wrapMode, int size)\n"
    "{\n"
    "    int guardedSize = max(size, 1);\n"
    "    if (wrapMode == 1u) return nonNegativeModulo(coordinate, guardedSize);\n"
    "    if (wrapMode == 2u)\n"
    "    {\n"
    "        int mirroredCoordinate = nonNegativeModulo(coordinate, 2 * guardedSize) >= guardedSize ? ~coordinate : coordinate;\n"
    "        return nonNegativeModulo(mirroredCoordinate, guardedSize);\n"
    "    }\n"
    "    return clamp(coordinate, 0, guardedSize - 1);\n"
    "}\n"
    "int4 manualTexelRead(uint textureMap, int2 texelPosition, int level)\n"
    "{\n"
    "    int3 loadLocation = int3(texelPosition, level);\n"
    "    float4 texelValue;\n"
    "    switch (textureMap)\n"
    "    {\n"
    "    case 0u: texelValue = tex[0].Load(loadLocation); break;\n"
    "    case 1u: texelValue = tex[1].Load(loadLocation); break;\n"
    "    case 2u: texelValue = tex[2].Load(loadLocation); break;\n"
    "    case 3u: texelValue = tex[3].Load(loadLocation); break;\n"
    "    case 4u: texelValue = tex[4].Load(loadLocation); break;\n"
    "    case 5u: texelValue = tex[5].Load(loadLocation); break;\n"
    "    case 6u: texelValue = tex[6].Load(loadLocation); break;\n"
    "    default: texelValue = tex[7].Load(loadLocation); break;\n"
    "    }\n"
    "    return int4(round(texelValue * 255.0));\n"
    "}\n"
    "uint3 manualTextureSize(uint textureMap)\n"
    "{\n"
    "    uint levelZeroWidth, levelZeroHeight, levelCount;\n"
    "    switch (textureMap)\n"
    "    {\n"
    "    case 0u: tex[0].GetDimensions(0u, levelZeroWidth, levelZeroHeight, levelCount); break;\n"
    "    case 1u: tex[1].GetDimensions(0u, levelZeroWidth, levelZeroHeight, levelCount); break;\n"
    "    case 2u: tex[2].GetDimensions(0u, levelZeroWidth, levelZeroHeight, levelCount); break;\n"
    "    case 3u: tex[3].GetDimensions(0u, levelZeroWidth, levelZeroHeight, levelCount); break;\n"
    "    case 4u: tex[4].GetDimensions(0u, levelZeroWidth, levelZeroHeight, levelCount); break;\n"
    "    case 5u: tex[5].GetDimensions(0u, levelZeroWidth, levelZeroHeight, levelCount); break;\n"
    "    case 6u: tex[6].GetDimensions(0u, levelZeroWidth, levelZeroHeight, levelCount); break;\n"
    "    default: tex[7].GetDimensions(0u, levelZeroWidth, levelZeroHeight, levelCount); break;\n"
    "    }\n"
    "    return uint3(levelZeroWidth, levelZeroHeight, levelCount);\n"
    "}\n"
    "int4 manualSampleNearest(uint textureMap, int2 scaledCoordinate, int level, uint wrapS, uint wrapT, int2 levelZeroSize)\n"
    "{\n"
    "    int2 texelPosition = int2(manualWrapCoordinate(scaledCoordinate.x >> (7 + level), wrapS, levelZeroSize.x >> level),\n"
    "                              manualWrapCoordinate(scaledCoordinate.y >> (7 + level), wrapT, levelZeroSize.y >> level));\n"
    "    return manualTexelRead(textureMap, texelPosition, level);\n"
    "}\n"
    "int4 manualSampleLinear(uint textureMap, int2 scaledCoordinate, int level, uint wrapS, uint wrapT, int2 levelZeroSize)\n"
    "{\n"
    "    int2 levelCoordinate = scaledCoordinate >> level;\n"
    "    int2 levelSize = levelZeroSize >> level;\n"
    "    int2 lowerTexel = int2(manualWrapCoordinate((levelCoordinate.x - 64) >> 7, wrapS, levelSize.x),\n"
    "                           manualWrapCoordinate((levelCoordinate.y - 64) >> 7, wrapT, levelSize.y));\n"
    "    int2 upperTexel = int2(manualWrapCoordinate((levelCoordinate.x + 64) >> 7, wrapS, levelSize.x),\n"
    "                           manualWrapCoordinate((levelCoordinate.y + 64) >> 7, wrapT, levelSize.y));\n"
    "    int2 blendWeight = (levelCoordinate - 64) & 0x7F;\n"
    "    int2 inverseWeight = 128 - blendWeight;\n"
    "    return (manualTexelRead(textureMap, lowerTexel, level) * inverseWeight.x * inverseWeight.y\n"
    "          + manualTexelRead(textureMap, int2(upperTexel.x, lowerTexel.y), level) * blendWeight.x * inverseWeight.y\n"
    "          + manualTexelRead(textureMap, int2(lowerTexel.x, upperTexel.y), level) * inverseWeight.x * blendWeight.y\n"
    "          + manualTexelRead(textureMap, upperTexel, level) * blendWeight.x * blendWeight.y) >> 14;\n"
    "}\n"
    "int4 textureSampleManual(uint textureMap, int2 fixedPointCoordinate)\n"
    "{\n"
    "    int4 modeWord = texMode[textureMap];\n"
    "    uint modeBits = uint(modeWord.x);\n"
    "    uint wrapS = modeBits & 3u;\n"
    "    uint wrapT = (modeBits >> 2) & 3u;\n"
    "    bool magnifyLinear = (modeBits & 16u) != 0u;\n"
    "    bool mipLinear = (modeBits & 32u) != 0u;\n"
    "    bool minifyLinear = (modeBits & 64u) != 0u;\n"
    "    bool diagonalLod = (modeBits & 128u) != 0u;\n"
    "    uint3 textureSize = manualTextureSize(textureMap);\n"
    "    int2 levelZeroSize = int2(textureSize.xy);\n"
    "    int maximumLod = min(modeWord.w, (int(textureSize.z) - 1) << 4);\n"
    "    int2 scaledCoordinate = int2((fixedPointCoordinate.x * levelZeroSize.x) / max(texDim[textureMap].x, 1),\n"
    "                                 (fixedPointCoordinate.y * levelZeroSize.y) / max(texDim[textureMap].y, 1));\n"
    "    float2 coordinateAsFloat = float2(scaledCoordinate);\n"
    "    float2 derivativeAlongX = abs(ddx_coarse(coordinateAsFloat));\n"
    "    float2 derivativeAlongY = abs(ddy_coarse(coordinateAsFloat));\n"
    "    float2 footprint = diagonalLod ? derivativeAlongX + derivativeAlongY : max(derivativeAlongX, derivativeAlongY);\n"
    "    float largestFootprint = max(footprint.x / 128.0, footprint.y / 128.0);\n"
    "    int levelOfDetail = modeWord.z;\n"
    "    if (largestFootprint != 0.0) levelOfDetail = int(floor(log2(largestFootprint) * 16.0)) + modeWord.y;\n"
    "    bool useLinear = levelOfDetail > 0 ? minifyLinear : magnifyLinear;\n"
    "    levelOfDetail = clamp(levelOfDetail, modeWord.z, maximumLod);\n"
    "    int baseLevel = levelOfDetail >> 4;\n"
    "    int levelFraction = levelOfDetail & 15;\n"
    "    if (!mipLinear && levelFraction >= 8) baseLevel = baseLevel + 1;\n"
    "    int4 sampledColor;\n"
    "    if (useLinear) sampledColor = manualSampleLinear(textureMap, scaledCoordinate, baseLevel, wrapS, wrapT, levelZeroSize);\n"
    "    else sampledColor = manualSampleNearest(textureMap, scaledCoordinate, baseLevel, wrapS, wrapT, levelZeroSize);\n"
    "    if (mipLinear && levelFraction != 0)\n"
    "    {\n"
    "        int4 nextLevelColor;\n"
    "        if (useLinear) nextLevelColor = manualSampleLinear(textureMap, scaledCoordinate, baseLevel + 1, wrapS, wrapT, levelZeroSize);\n"
    "        else nextLevelColor = manualSampleNearest(textureMap, scaledCoordinate, baseLevel + 1, wrapS, wrapT, levelZeroSize);\n"
    "        sampledColor = (sampledColor * (16 - levelFraction) + nextLevelColor * levelFraction) >> 4;\n"
    "    }\n"
    "    return sampledColor;\n"
    "}\n";

// The same in GLSL: only the reads differ (each call has its own texture as a parameter, so no switch)
const char* const kManualReadsGLSL =
    "int4 manualTexelRead(TEXTURE_TYPE map, int2 texelPosition, int level)\n"
    "{\n"
    "    return int4(round(texelFetch(map, texelPosition, level) * 255.0));\n"
    "}\n"
    "uint3 manualTextureSize(TEXTURE_TYPE map)\n"
    "{\n"
    "    return uint3(uint2(textureSize(map, 0)), uint(textureQueryLevels(map)));\n"
    "}\n";

void replaceAll(std::string& text, const std::string& from, const std::string& to)
{
    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) text.replace(at, from.size(), to);
}

// kManualSamplingHLSL with kManualReadsGLSL in place of its two switch functions
const char* manualSamplingGLSL()
{
    static const std::string text = [] {
        std::string glsl = kManualSamplingHLSL;
        const size_t readsStart = glsl.find("int4 manualTexelRead("), readsEnd = glsl.find("int4 manualSampleNearest(");
        glsl.replace(readsStart, readsEnd - readsStart, kManualReadsGLSL);
        const size_t samplersStart = glsl.find("int4 manualSampleNearest(");
        std::string samplers = glsl.substr(samplersStart);
        replaceAll(samplers, "Nearest(uint textureMap", "Nearest(TEXTURE_TYPE map");
        replaceAll(samplers, "Linear(uint textureMap", "Linear(TEXTURE_TYPE map");
        replaceAll(samplers, "textureSampleManual(uint textureMap", "textureSampleManual(TEXTURE_TYPE map, uint textureMap");
        for (const char* function : {"manualTexelRead(", "manualTextureSize(", "manualSampleNearest(", "manualSampleLinear("})
            replaceAll(samplers, std::string(function) + "textureMap", std::string(function) + "map");
        return glsl.substr(0, samplersStart) + samplers;
    }();
    return text.c_str();
}

const char* const kTevRegisterNames[4] = {"tevPrevious", "tevColor0", "tevColor1", "tevColor2"};
const int kKonstFractionTable[8] = {255, 223, 191, 159, 128, 96, 64, 32};

// One combiner word (colour or alpha form) split into its fields.
struct CombinerFields
{
    uint32_t operandA, operandB, operandC, operandD;
    uint32_t bias, operation, clampToByte, scale, destination;
};

void decodeCombinerControl(CombinerFields& fields, uint32_t word)
{
    fields.bias = bitField(word, 16, 2);
    fields.operation = bitField(word, 18, 1);
    fields.clampToByte = bitField(word, 19, 1);
    fields.scale = bitField(word, 20, 2);
    fields.destination = bitField(word, 22, 2);
}

CombinerFields decodeColorCombiner(uint32_t word)
{
    CombinerFields fields{};
    fields.operandD = bitField(word, 0, 4);
    fields.operandC = bitField(word, 4, 4);
    fields.operandB = bitField(word, 8, 4);
    fields.operandA = bitField(word, 12, 4);
    decodeCombinerControl(fields, word);
    return fields;
}

CombinerFields decodeAlphaCombiner(uint32_t word)
{
    CombinerFields fields{};
    fields.operandD = bitField(word, 4, 3);
    fields.operandC = bitField(word, 7, 3);
    fields.operandB = bitField(word, 10, 3);
    fields.operandA = bitField(word, 13, 3);
    decodeCombinerControl(fields, word);
    return fields;
}

// A float made an int the way Direct3D does it, saturating (shader_language.cpp toInt): HLSL's own
// conversion, a function in GLSL. Only for values that can be out of range; a colour never is.
const char* toIntText(const char* hlslType)
{
    if (!ShaderIsGlsl()) return hlslType;
    if (std::strcmp(hlslType, "int2") == 0) return "toInt2";
    return std::strcmp(hlslType, "int3") == 0 ? "toInt3" : "toInt";
}

// One texture read of a stage: the map is known here, so GLSL names the map's texture itself (HLSL
// goes through a switch that its compiler resolves; a GLSL driver would have to do that for each
// read in each pipeline it makes)
std::string textureReadText(const PSKey& key, uint32_t textureMap, const std::string& coordinateText)
{
    const bool manual = (key.flags & PSF_MANUAL_SAMPLING) != 0;
    const std::string map = std::to_string(textureMap);
    if (!ShaderIsGlsl()) return std::string(manual ? "textureSampleManual(" : "textureSampleNormalPath(") + map + "u, " + coordinateText + ")";
    if (manual) return "textureSampleManual(tex" + map + ", " + map + "u, " + coordinateText + ")";
    return "int4(round(texture(SAMPLED(" + map + "), textureCoordinateNormalPath(" + map + "u, " + coordinateText + ")) * 255.0))";
}

// ".xyzw"-style swizzle that applies swap table `swapTable` (two KSEL words per table).
std::string swapTableSwizzle(const PSKey& key, uint32_t swapTable)
{
    static const char kChannelLetters[] = "rgba";
    const uint32_t redGreenWord = key.ksel[2 * swapTable];
    const uint32_t blueAlphaWord = key.ksel[2 * swapTable + 1];
    std::string swizzle = ".";
    swizzle += kChannelLetters[bitField(redGreenWord, 0, 2)];
    swizzle += kChannelLetters[bitField(redGreenWord, 2, 2)];
    swizzle += kChannelLetters[bitField(blueAlphaWord, 0, 2)];
    swizzle += kChannelLetters[bitField(blueAlphaWord, 2, 2)];
    return swizzle;
}

std::string konstColorText(uint32_t selector)
{
    static const char* const kKonstColorSwizzles[5] = {".rgb", ".rrr", ".ggg", ".bbb", ".aaa"};
    if (selector < 8)
    {
        const std::string fractionText = std::to_string(kKonstFractionTable[selector]);
        return "int3(" + fractionText + ", " + fractionText + ", " + fractionText + ")";
    }
    if (selector < 12) return "int3(0, 0, 0)";
    return "konst[" + std::to_string(selector & 3) + "]" + kKonstColorSwizzles[(selector - 12) / 4];
}

std::string konstAlphaText(uint32_t selector)
{
    static const char* const kKonstAlphaSwizzles[4] = {".r", ".g", ".b", ".a"};
    if (selector < 8) return std::to_string(kKonstFractionTable[selector]);
    if (selector < 16) return "0";
    return "konst[" + std::to_string(selector & 3) + "]" + kKonstAlphaSwizzles[(selector - 16) / 4];
}

std::string tevColorInputText(uint32_t selector, bool operandAOrB)
{
    if (selector < 8) return std::string(kTevRegisterNames[selector >> 1]) + ((selector & 1) ? ".aaa" : ".rgb");
    switch (selector)
    {
    case 8: return "textureColor.rgb";
    case 9: return "textureColor.aaa";
    case 10: return "rasterColor.rgb";
    case 11: return "rasterColor.aaa";
    case 12: return "int3(255, 255, 255)";
    case 13: return "int3(128, 128, 128)";
    case 14: return "konstValue.rgb";
    default: return (kTevZeroFromConstant && operandAOrB) ? "zero.rgb" : "int3(0, 0, 0)";
    }
}

std::string tevAlphaInputText(uint32_t selector)
{
    if (selector < 4) return std::string(kTevRegisterNames[selector]) + ".a";
    switch (selector)
    {
    case 4: return "textureColor.a";
    case 5: return "rasterColor.a";
    case 6: return "konstValue.a";
    default: return "0";
    }
}

std::string rasterSourceText(uint32_t rasterChannel)
{
    switch (rasterChannel)
    {
    case 0: return "int4(round(interpolatedColor0 * 255.0))";
    case 1: return "int4(round(interpolatedColor1 * 255.0))";
    case 5: return "int4(bumpAlpha, bumpAlpha, bumpAlpha, bumpAlpha)";
    case 6: return "int4(1, 1, 1, 1) * (bumpAlpha | (bumpAlpha >> 5))";
    default: return "int4(0, 0, 0, 0)";
    }
}

std::string wrappedComponentText(uint32_t wrapSetting, const std::string& componentText)
{
    if (wrapSetting == 0) return componentText;
    if (wrapSetting >= 6) return "0";
    const uint32_t wrapMask = ((256u >> (wrapSetting - 1)) * 128u) - 1u;
    return "(" + componentText + " & " + std::to_string(wrapMask) + ")";
}

// The regular combine (P12) for the lanes `lanes` (".rgb" or ".a"), written out with the stage's
// bias, scale and operation already applied: terms that would add 0 or shift by 0 are left out.
std::string regularCombineText(const CombinerFields& fields, const char* lanes)
{
    const std::string inputA = std::string("tevInputA") + lanes;
    const std::string inputB = std::string("tevInputB") + lanes;
    const std::string inputC = std::string("tevInputC") + lanes;
    const std::string inputD = std::string("tevInputD") + lanes;
    const uint32_t scaleShift = fields.scale == 1 ? 1u : (fields.scale == 2 ? 2u : 0u);
    const std::string shiftText = scaleShift != 0 ? " << " + std::to_string(scaleShift) : std::string();
    std::string offsetTerm = inputD;
    if (fields.bias == 1) offsetTerm = "(" + inputD + " + 128)";
    if (fields.bias == 2) offsetTerm = "(" + inputD + " - 128)";
    if (scaleShift != 0) offsetTerm = "(" + offsetTerm + shiftText + ")";
    std::string interpolationTerm = "((" + inputA + " << 8) + (" + inputB + " - " + inputA + ") * (" + inputC + " + (" + inputC + " >> 7)))";
    if (scaleShift != 0) interpolationTerm = "(" + interpolationTerm + shiftText + ")";
    if (fields.scale != 3) interpolationTerm = "(" + interpolationTerm + (fields.operation ? " + 127)" : " + 128)");
    interpolationTerm = "(" + interpolationTerm + " >> 8)";
    const std::string combined = offsetTerm + (fields.operation ? " - " : " + ") + interpolationTerm;
    return fields.scale == 3 ? "((" + combined + ") >> 1)" : combined;
}

// The value one compare mode looks at: red, red-green or red-green-blue as one number.
std::string compareOperandText(const char* operandName, uint32_t compareMode)
{
    const std::string operand = operandName;
    if (compareMode == 0) return operand + ".r";
    if (compareMode == 1) return "(" + operand + ".r + 256 * " + operand + ".g)";
    return "(" + operand + ".r + 256 * " + operand + ".g + 65536 * " + operand + ".b)";
}

std::string colorCombineText(const CombinerFields& fields)
{
    if (fields.bias != 3) return regularCombineText(fields, ".rgb");
    const std::string relation = fields.operation ? " == " : " > ";
    if (fields.scale == 3 && ShaderIsGlsl())   // (GLSL compares vectors with functions, and mix() is its select)
        return std::string("tevInputD.rgb + mix(int3(0, 0, 0), tevInputC.rgb, ") + (fields.operation ? "equal" : "greaterThan") +
               "(tevInputA.rgb, tevInputB.rgb))";
    if (fields.scale == 3) return "tevInputD.rgb + ((tevInputA.rgb" + relation + "tevInputB.rgb) ? tevInputC.rgb : int3(0, 0, 0))";
    return "tevInputD.rgb + ((" + compareOperandText("tevInputA", fields.scale) + relation + compareOperandText("tevInputB", fields.scale) +
           ") ? tevInputC.rgb : int3(0, 0, 0))";
}

std::string alphaCombineText(const CombinerFields& fields)
{
    if (fields.bias != 3) return regularCombineText(fields, ".a");
    const std::string relation = fields.operation ? " == " : " > ";
    if (fields.scale == 3) return "tevInputD.a + ((tevInputA.a" + relation + "tevInputB.a) ? tevInputC.a : 0)";
    return "tevInputD.a + ((" + compareOperandText("tevInputA", fields.scale) + relation + compareOperandText("tevInputB", fields.scale) +
           ") ? tevInputC.a : 0)";
}

void writeMaskedOperand(ShaderTextBuilder& text, const char* operandName, const std::string& colorText, const std::string& alphaText)
{
    if (g_gxScalarTevMask)
    {
        // Mali: no AND of two non-constant vectors, so each lane is masked alone
        const std::string colorPartName = std::string(operandName) + "ColorPart";
        text.addLine("        int3 ", colorPartName, " = ", colorText, ";");
        text.addLine("        int4 ", operandName, " = int4(", colorPartName, ".r & 255, ", colorPartName, ".g & 255, ", colorPartName,
                     ".b & 255, (", alphaText, ") & 255);");
    }
    else
    {
        text.addLine("        int4 ", operandName, " = int4(", colorText, ", ", alphaText, ") & int4(255, 255, 255, 255);");
    }
}

std::string alphaComparisonText(uint32_t comparison, const char* referenceText)
{
    static const char* const kAlphaRelations[8] = {"", " < ", " == ", " <= ", " > ", " != ", " >= ", ""};
    if (comparison == 0) return "false";
    if (comparison == 7) return "true";
    return std::string("tevPrevious.a") + kAlphaRelations[comparison] + referenceText;
}

// GLSL has no semantics on struct members and no arguments to main(): the inputs and outputs are
// global variables. The generated code keeps its structs (a function gxPixelMain), and main() copies
// between them and the variables, so the code itself is the same in both languages.
void writePixelInterfaceGlsl(ShaderTextBuilder& text, const PSKey& key, const PixelCounts& counts)
{
    const bool pixelLightingFlag = (key.flags & PSF_PIXEL_LIGHTING) != 0;
    auto addInput = [&text](uint32_t location, const char* type, const std::string& name) {
        text.addLine("layout(location = ", location, ") ", g_interpModifier, "in ", type, " ", name, ";");
    };
    addInput(kGlslVaryingColor0, "float4", "inChannelColor0");
    addInput(kGlslVaryingColor0 + 1, "float4", "inChannelColor1");
    addInput(kGlslVaryingClipPosition, "float4", "inGxClipPosition");
    if (pixelLightingFlag)
    {
        addInput(kGlslVaryingNormal, "float3", "inLightingNormal");
        addInput(kGlslVaryingViewPosition, "float3", "inLightingViewPosition");
    }
    for (uint32_t coordinateIndex = 0; coordinateIndex < counts.texgenCount; ++coordinateIndex)
        addInput(kGlslVaryingTexture0 + coordinateIndex, "float3", indexedName("inGeneratedCoordinate", coordinateIndex));
    const char* const targetType = (key.flags & PSF_UINT_OUT) ? "uint4" : "float4";
    if (g_glslDualSource)
    {
        text.addLine("layout(location = 0, index = 0) out ", targetType, " outTargetColor;");
        text.addLine("layout(location = 0, index = 1) out float4 outSecondBlendSource;");
    }
    else
        text.addLine("layout(location = 0) out ", targetType, " outTargetColor;");

    text.addLine("struct PixelInput");
    text.addLine("{");
    text.addLine("    float4 rasterPosition;");
    text.addLine("    float4 channelColor0;");
    text.addLine("    float4 channelColor1;");
    text.addLine("    float4 gxClipPosition;");
    if (pixelLightingFlag) text.addLine("    float3 lightingNormal;\n    float3 lightingViewPosition;");
    for (uint32_t coordinateIndex = 0; coordinateIndex < counts.texgenCount; ++coordinateIndex)
        text.addLine("    float3 generatedCoordinate", coordinateIndex, ";");
    text.addLine("};");
    text.addLine("struct PixelOutput");
    text.addLine("{");
    text.addLine("    ", targetType, " targetColor;");
    text.addLine("    float4 secondBlendSource;");
    if (key.perPixelDepth != 0) text.addLine("    float pixelDepth;");
    text.addLine("};");
}

void writePixelMainGlsl(ShaderTextBuilder& text, const PSKey& key, const PixelCounts& counts)
{
    text.addLine("void main()");
    text.addLine("{");
    text.addLine("    PixelInput pixelInput;");
    text.addLine("    pixelInput.rasterPosition = gl_FragCoord;");
    text.addLine("    pixelInput.channelColor0 = inChannelColor0;");
    text.addLine("    pixelInput.channelColor1 = inChannelColor1;");
    text.addLine("    pixelInput.gxClipPosition = inGxClipPosition;");
    if (key.flags & PSF_PIXEL_LIGHTING)
    {
        text.addLine("    pixelInput.lightingNormal = inLightingNormal;");
        text.addLine("    pixelInput.lightingViewPosition = inLightingViewPosition;");
    }
    for (uint32_t coordinateIndex = 0; coordinateIndex < counts.texgenCount; ++coordinateIndex)
        text.addLine("    pixelInput.generatedCoordinate", coordinateIndex, " = inGeneratedCoordinate", coordinateIndex, ";");
    text.addLine("    PixelOutput pixelOutput = gxPixelMain(pixelInput);");
    text.addLine("    outTargetColor = pixelOutput.targetColor;");
    if (g_glslDualSource) text.addLine("    outSecondBlendSource = pixelOutput.secondBlendSource;");
    if (key.perPixelDepth != 0) text.addLine("    gl_FragDepth = pixelOutput.pixelDepth;");
    text.addLine("}");
}

void writePixelInterface(ShaderTextBuilder& text, const PSKey& key, const PixelCounts& counts)
{
    const bool pixelLightingFlag = (key.flags & PSF_PIXEL_LIGHTING) != 0;
    if (ShaderIsGlsl())
    {
        writePixelInterfaceGlsl(text, key, counts);
        return;
    }
    text.addLine("struct PixelInput");
    text.addLine("{");
    text.addLine("    float4 rasterPosition : SV_Position;");
    text.addLine("    ", g_interpModifier, "float4 channelColor0 : COLOR0;");
    text.addLine("    ", g_interpModifier, "float4 channelColor1 : COLOR1;");
    text.addLine("    ", g_interpModifier, "float4 gxClipPosition : TEXCOORD8;");
    if (pixelLightingFlag)
    {
        text.addLine("    ", g_interpModifier, "float3 lightingNormal : TEXCOORD9;");
        text.addLine("    ", g_interpModifier, "float3 lightingViewPosition : TEXCOORD10;");
    }
    for (uint32_t coordinateIndex = 0; coordinateIndex < counts.texgenCount; ++coordinateIndex)
        text.addLine("    ", g_interpModifier, "float3 generatedCoordinate", coordinateIndex, " : TEXCOORD", coordinateIndex, ";");
    text.addLine("};");
    text.addLine("struct PixelOutput");
    text.addLine("{");
    text.addLine("    ", (key.flags & PSF_UINT_OUT) ? "uint4" : "float4", " targetColor : SV_Target0;");
    text.addLine("    float4 secondBlendSource : SV_Target1;");
    if (key.perPixelDepth != 0) text.addLine("    float pixelDepth : SV_Depth;");
    text.addLine("};");
}

// The helpers a pixel shader may call, each after the helpers it calls itself (see helpersCalledBy).
// The two idot forms share a name; the int4 form is asked for by kPixelHelperIntegerDot4.
const HelperFunction kPixelHelpers[] = {
    {"pick4", SHARED_PICK4_HLSL, true},
    {"ipick4", SHARED_IPICK4_HLSL, true},
    {"ipick3", SHARED_IPICK3_HLSL, true},
    {"idot", SHARED_IDOT3_HLSL, true},
    {"idot", SHARED_IDOT4_HLSL, false},
    {"textureSampleNormalPath", SHARED_SAMPLE_NORMAL_PATH_HLSL, true},
    {"textureSampleManual", kManualSamplingHLSL, true},
};
constexpr uint32_t kPixelHelperIntegerDot4 = 1u << 4;   // (in both lists)

std::string pixelHelpersFor(const std::string& shaderCode, uint32_t requestedHelpers)
{
    if (!ShaderIsGlsl()) return helpersCalledBy(shaderCode, kPixelHelpers, std::size(kPixelHelpers), requestedHelpers);
    static const HelperFunction kPixelHelpersGlsl[] = {
        {"pick4", SHARED_PICK4_HLSL, true},
        {"ipick4", SHARED_IPICK4_HLSL, true},
        {"ipick3", SHARED_IPICK3_HLSL, true},
        {"idot", SHARED_IDOT3_HLSL, true},
        {"idot", SHARED_IDOT4_HLSL, false},
        {"textureCoordinateNormalPath", SHARED_TEXTURE_COORDINATE_GLSL, true},
        {"textureSampleManual", manualSamplingGLSL(), true},
    };
    return helpersCalledBy(shaderCode, kPixelHelpersGlsl, std::size(kPixelHelpersGlsl), requestedHelpers);
}

// The texture maps a key's generated code reads (textureReadText's calls)
uint32_t texturesRead(const PSKey& key, const PixelCounts& counts, uint32_t stageCount)
{
    if (counts.texgenCount == 0) return 0;
    uint32_t maps = 0;
    for (uint32_t indirectIndex = 0; indirectIndex < counts.indirectStageCount; ++indirectIndex)
        maps |= 1u << bitField(key.indOrder, 6 * indirectIndex, 3);
    for (uint32_t stageIndex = 0; stageIndex < stageCount; ++stageIndex)
    {
        const uint32_t orderField = bitField(key.tevOrder[stageIndex / 2], 12 * (stageIndex & 1), 12);
        if (bitField(orderField, 6, 1)) maps |= 1u << bitField(orderField, 0, 3);
    }
    return maps;
}

// The z texture (P16: zTexType's operation field) changes the depth only when some TEV stage ran.
bool depthTextureApplies(const PSKey& key, uint32_t stageCount)
{
    return bitField(key.zTexType, 2, 2) != 0 && stageCount > 0;
}

void writePixelDeclarations(ShaderTextBuilder& text, const PSKey& key, uint32_t textures)
{
    const bool pixelLightingFlag = (key.flags & PSF_PIXEL_LIGHTING) != 0;
    const bool manualSamplingFlag = (key.flags & PSF_MANUAL_SAMPLING) != 0;
    text.addLine("// GX pixel shader, specialised for one TEV state");
    text.addLine(ShaderIsGlsl() ? GlslConstantBlock(false, "PixelConstants") : std::string("cbuffer PixelConstants : register(b0)"));
    text.addLine("{");
    text.addLine("    int4 colors[4];");
    text.addLine("    int4 konst[4];");
    text.addLine("    int4 alphaRef;");
    text.addLine("    int4 texDim[8];");
    text.addLine("    int4 indTexScale[4];");
    text.addLine("    int4 indTexMtx[6];");
    text.addLine("    int4 zBias[2];");
    text.addLine("    float4 fogF;");
    text.addLine("    int4 fogI;");
    text.addLine("    int4 fogColor;");
    text.addLine("    float4 fogRange[3];");
    text.addLine("    float4 depthParams;");
    text.addLine("    int4 zero;");
    text.addLine("    float4 zSlope;");
    text.addLine("    float4 efbScale;");
    if (pixelLightingFlag || manualSamplingFlag)
    {
        text.addLine("    uint4 lightChan;");
        text.addLine("    int4 lightMat[4];");
        text.addLine("    uint4 lightMisc;");
    }
    if (manualSamplingFlag) text.addLine("    int4 texMode[8];");
    text.addLine("};");
    if (ShaderIsGlsl())
        text.addText(GlslTextures(textures));
    else
    {
        text.addLine("Texture2D tex[8] : register(t0);");
        text.addLine("SamplerState samp[8] : register(s0);");
    }
    if (pixelLightingFlag) text.addLine(PixelLightingHLSL());
}

void writeFixedPointCoordinates(ShaderTextBuilder& text, const PixelCounts& counts)
{
    for (uint32_t coordinateIndex = 0; coordinateIndex < counts.texgenCount; ++coordinateIndex)
    {
        const std::string inputName = indexedName("coordinateInput", coordinateIndex);
        const std::string projectedName = indexedName("projectedCoordinate", coordinateIndex);
        text.addLine("    float3 ", inputName, " = pixelInput.generatedCoordinate", coordinateIndex, ";");
        text.addLine("    float2 ", projectedName, " = ", inputName, ".z == 0.0 ? ", inputName, ".xy : ", inputName, ".xy / ", inputName, ".z;");
        text.addLine("    int2 fixedCoordinate", coordinateIndex, " = ", toIntText("int2"), "((", projectedName, " * float2(texDim[", coordinateIndex,
                     "].zw)) * 128.0);");
    }
}

void writeIndirectLookups(ShaderTextBuilder& text, const PSKey& key, const PixelCounts& counts)
{
    for (uint32_t indirectIndex = 0; indirectIndex < counts.indirectStageCount; ++indirectIndex)
    {
        const uint32_t indirectMap = bitField(key.indOrder, 6 * indirectIndex, 3);
        uint32_t indirectCoordinate = bitField(key.indOrder, 6 * indirectIndex + 3, 3);
        if (indirectCoordinate >= counts.texgenCount) indirectCoordinate = 0;
        if (counts.texgenCount > 0)
            text.addLine("    int3 indirectValue", indirectIndex, " = ",
                         textureReadText(key, indirectMap, indexedName("fixedCoordinate", indirectCoordinate) + " >> indTexScale[" + std::to_string(indirectIndex) + "].xy"),
                         ".abg;");
        else
            text.addLine("    int3 indirectValue", indirectIndex, " = int3(0, 0, 0);");
    }
}

void writeTevStage(ShaderTextBuilder& text, const PSKey& key, const PixelCounts& counts, uint32_t stageIndex)
{
    static const uint32_t kBumpAlphaShifts[4] = {0, 5, 4, 3};
    static const uint32_t kIndirectFormatShifts[4] = {0, 3, 4, 5};
    static const char* const kIndirectComponents[3] = {"x", "y", "z"};

    const uint32_t orderField = bitField(key.tevOrder[stageIndex / 2], 12 * (stageIndex & 1), 12);
    const uint32_t textureMap = bitField(orderField, 0, 3);
    uint32_t textureCoordinate = bitField(orderField, 3, 3);
    const bool textureEnable = bitField(orderField, 6, 1) != 0;
    const uint32_t rasterChannel = bitField(orderField, 7, 3);
    if (textureCoordinate >= counts.texgenCount) textureCoordinate = 0;

    const uint32_t indirectWord = key.tevInd[stageIndex];
    const uint32_t indirectStage = bitField(indirectWord, 0, 2);
    const uint32_t indirectFormat = bitField(indirectWord, 2, 2);
    const uint32_t indirectBias = bitField(indirectWord, 4, 3);
    const uint32_t bumpAlphaSelect = bitField(indirectWord, 7, 2);
    const uint32_t indirectMatrix = bitField(indirectWord, 9, 4);
    const uint32_t wrapS = bitField(indirectWord, 13, 3);
    const uint32_t wrapT = bitField(indirectWord, 16, 3);
    const bool addPrevious = bitField(indirectWord, 20, 1) != 0;
    const bool hasIndirect = indirectStage < counts.indirectStageCount;
    const bool hasIndirectOffset = hasIndirect && (indirectMatrix & 3) != 0 && counts.texgenCount > 0;
    const std::string indirectValueName = indexedName("indirectValue", indirectStage);
    const std::string coordinateName = indexedName("fixedCoordinate", textureCoordinate);

    text.addLine("    {   // TEV stage ", stageIndex);
    if (hasIndirect && bumpAlphaSelect != 0)
        text.addLine("        bumpAlpha = (", indirectValueName, ".", kIndirectComponents[bumpAlphaSelect - 1], " << ",
                     kBumpAlphaShifts[indirectFormat], ") & 248;");
    if (hasIndirectOffset)
    {
        const int biasAddend = indirectFormat == 0 ? -128 : 1;
        text.addLine("        int3 indirectOffsetSource = ", indirectValueName, " >> ", kIndirectFormatShifts[indirectFormat], ";");
        for (uint32_t componentIndex = 0; componentIndex < 3; ++componentIndex)
            if (indirectBias & (1u << componentIndex))
                text.addLine("        indirectOffsetSource.", kIndirectComponents[componentIndex], " = indirectOffsetSource.",
                             kIndirectComponents[componentIndex], " + (", biasAddend, ");");
        const uint32_t matrixRow = 2 * ((indirectMatrix & 3) - 1);
        const uint32_t matrixKind = indirectMatrix >> 2;
        if (matrixKind == 0)
            text.addLine("        int2 indirectOffset = int2(idot(indTexMtx[", matrixRow, "].xyz, indirectOffsetSource), idot(indTexMtx[",
                         matrixRow + 1, "].xyz, indirectOffsetSource)) >> 3;");
        else
            text.addLine("        int2 indirectOffset = (", coordinateName, " * indirectOffsetSource.", matrixKind == 1 ? "xx" : "yy", ") >> 8;");
        text.addLine("        int matrixScaleShift = indTexMtx[", matrixRow, "].w;");
        text.addLine("        indirectOffset = matrixScaleShift >= 0 ? indirectOffset >> matrixScaleShift : indirectOffset << (-matrixScaleShift);");
    }
    if (counts.texgenCount > 0)
    {
        text.addLine("        int2 wrappedCoordinate = int2(", wrappedComponentText(wrapS, coordinateName + ".x"), ", ",
                     wrappedComponentText(wrapT, coordinateName + ".y"), ");");
        text.addLine("        tevCoordinate = ", addPrevious ? "tevCoordinate + " : "", "wrappedCoordinate",
                     hasIndirectOffset ? " + indirectOffset" : "", ";");
        text.addLine("        tevCoordinate = (tevCoordinate << 8) >> 8;");
    }

    // raster, texture and konst values of the stage; the raster and konst values only when an input
    // of the stage reads them (P8, P10), so the compiler is not handed code it would only drop
    const CombinerFields colorFields = decodeColorCombiner(key.colorComb[stageIndex]);
    const CombinerFields alphaFields = decodeAlphaCombiner(key.alphaComb[stageIndex]);
    auto colorInputsRead = [&colorFields](uint32_t firstSelector, uint32_t lastSelector) {
        for (uint32_t selector : {colorFields.operandA, colorFields.operandB, colorFields.operandC, colorFields.operandD})
            if (selector >= firstSelector && selector <= lastSelector) return true;
        return false;
    };
    auto alphaInputRead = [&alphaFields](uint32_t wantedSelector) {
        return alphaFields.operandA == wantedSelector || alphaFields.operandB == wantedSelector || alphaFields.operandC == wantedSelector ||
               alphaFields.operandD == wantedSelector;
    };
    if (colorInputsRead(10, 11) || alphaInputRead(5))
    {
        text.addLine("        int4 rasterSource = ", rasterSourceText(rasterChannel), ";");
        text.addLine("        int4 rasterColor = rasterSource", swapTableSwizzle(key, bitField(key.alphaComb[stageIndex], 0, 2)), ";");
    }
    if (textureEnable && counts.texgenCount > 0)
    {
        text.addLine("        rawTextureColor = ", textureReadText(key, textureMap, "tevCoordinate"), ";");
        text.addLine("        int4 textureColor = rawTextureColor", swapTableSwizzle(key, bitField(key.alphaComb[stageIndex], 2, 2)), ";");
    }
    else if (counts.texgenCount == 0)
    {
        text.addLine("        int4 textureColor = int4(0, 0, 0, 0);");
    }
    else
    {
        text.addLine("        int4 textureColor = int4(255, 255, 255, 255);");
    }
    const uint32_t kselWord = key.ksel[stageIndex / 2];
    const bool oddStage = (stageIndex & 1) != 0;
    const uint32_t konstColorSelector = bitField(kselWord, oddStage ? 14 : 4, 5);
    const uint32_t konstAlphaSelector = bitField(kselWord, oddStage ? 19 : 9, 5);
    if (colorInputsRead(14, 14) || alphaInputRead(6))
        text.addLine("        int4 konstValue = int4(", konstColorText(konstColorSelector), ", ", konstAlphaText(konstAlphaSelector), ");");

    // operands and the combine
    writeMaskedOperand(text, "tevInputA", tevColorInputText(colorFields.operandA, true), tevAlphaInputText(alphaFields.operandA));
    writeMaskedOperand(text, "tevInputB", tevColorInputText(colorFields.operandB, true), tevAlphaInputText(alphaFields.operandB));
    writeMaskedOperand(text, "tevInputC", tevColorInputText(colorFields.operandC, false), tevAlphaInputText(alphaFields.operandC));
    text.addLine("        int4 tevInputD = int4(", tevColorInputText(colorFields.operandD, false), ", ", tevAlphaInputText(alphaFields.operandD), ");");
    text.addLine("        int3 colorResult = ", colorCombineText(colorFields), ";");
    text.addLine("        int alphaResult = ", alphaCombineText(alphaFields), ";");
    if (colorFields.clampToByte)
        text.addLine("        colorResult = clamp(colorResult, int3(0, 0, 0), int3(255, 255, 255));");
    else
        text.addLine("        colorResult = clamp(colorResult, int3(-1024, -1024, -1024), int3(1023, 1023, 1023));");
    if (alphaFields.clampToByte)
        text.addLine("        alphaResult = clamp(alphaResult, 0, 255);");
    else
        text.addLine("        alphaResult = clamp(alphaResult, -1024, 1023);");
    text.addLine("        ", kTevRegisterNames[colorFields.destination], ".rgb = colorResult;");
    text.addLine("        ", kTevRegisterNames[alphaFields.destination], ".a = alphaResult;");
    text.addLine("    }");
}

void writeAlphaTest(ShaderTextBuilder& text, const PSKey& key, bool earlyDepth)
{
    static const char* const kLogicOperators[4] = {" && ", " || ", " != ", " == "};
    const int pretest = AlphaTestPretest(key.alphaFunc);
    if (pretest == 1 || (pretest == 0 && earlyDepth)) return;
    text.addLine("    bool alphaComparison0 = ", alphaComparisonText(bitField(key.alphaFunc, 0, 3), "alphaRef.x"), ";");
    text.addLine("    bool alphaComparison1 = ", alphaComparisonText(bitField(key.alphaFunc, 3, 3), "alphaRef.y"), ";");
    text.addLine("    if (!(alphaComparison0", kLogicOperators[bitField(key.alphaFunc, 6, 2)], "alphaComparison1)) discard;");
}

void writeDepthValue(ShaderTextBuilder& text, const PSKey& key, uint32_t stageCount)
{
    text.addLine("    int depthValue;");
    if (key.flags & PSF_ZFREEZE)
    {
        text.addLine("    float2 scaledPixelPosition = pixelInput.rasterPosition.xy * efbScale.xy;");
        text.addLine("    depthValue = ", toIntText("int"), "((zSlope.z + zSlope.x * scaledPixelPosition.x) + zSlope.y * scaledPixelPosition.y);");
    }
    else
    {
        text.addLine("    depthValue = int(depthParams.x) + ", toIntText("int"), "((pixelInput.gxClipPosition.z / pixelInput.gxClipPosition.w) * depthParams.y);");
    }
    text.addLine("    depthValue = clamp(depthValue, 0, 16777215);");
    const uint32_t depthTextureOperation = bitField(key.zTexType, 2, 2);
    if (depthTextureApplies(key, stageCount))
    {
        text.addLine("    depthValue = idot(zBias[0], rawTextureColor) + zBias[1].w", depthTextureOperation == 1 ? " + depthValue" : "", ";");
        text.addLine("    depthValue = depthValue & 16777215;");
    }
    if (key.perPixelDepth != 0) text.addLine("    pixelOutput.pixelDepth = float(depthValue) / 16777216.0;");
}

void writeDither(ShaderTextBuilder& text, const PSKey& key)
{
    if ((key.flags & PSF_DITHER) == 0) return;
    text.addLine("    int2 ditherPosition = int2(pixelInput.rasterPosition.xy) & 1;");
    text.addLine("    tevPrevious.rgb = (tevPrevious.rgb - (tevPrevious.rgb >> 6)) + (ditherPosition.x ^ ditherPosition.y) * 2 + ditherPosition.y;");
}

void writeFog(ShaderTextBuilder& text, const PSKey& key)
{
    const uint32_t fogFunction = bitField(key.fogType, 0, 3);
    const bool fogProjection = bitField(key.fogType, 3, 1) != 0;
    const bool fogRangeAdjust = bitField(key.fogType, 4, 1) != 0;
    if (fogFunction < 2) return;
    if (fogProjection)
        text.addLine("    float fogDepth = (fogF.x * float(depthValue)) / 16777216.0;");
    else
        text.addLine("    float fogDepth = (fogF.x * 16777216.0) / float(fogI.y - (depthValue >> fogI.w));");
    if (fogRangeAdjust)
    {
        text.addLine("    float rangeOffset = (2.0 * (pixelInput.rasterPosition.x / fogF.w)) - 1.0 - fogF.z;");
        text.addLine("    float rangeIndex = ", ShaderIsGlsl() ? "clampFloat" : "clamp", "(9.0 - abs(rangeOffset) * 9.0, 0.0, 9.0);");
        text.addLine("    uint rangeLower = uint(rangeIndex);");
        text.addLine("    uint rangeUpper = rangeLower + 1u;");
        text.addLine("    float rangeFactor = lerp(fogRange[rangeLower >> 2][rangeLower & 3u], fogRange[rangeUpper >> 2][rangeUpper & 3u], frac(rangeIndex));");
        text.addLine("    fogDepth = fogDepth * (sqrt(rangeOffset * rangeOffset + rangeFactor * rangeFactor) / rangeFactor);");
    }
    text.addLine("    float fogAmount = ", ShaderIsGlsl() ? "clampFloat" : "clamp", "(fogDepth - fogF.y, 0.0, 1.0);");
    switch (fogFunction)
    {
    case 4: text.addLine("    fogAmount = 1.0 - exp2(-8.0 * fogAmount);"); break;
    case 5: text.addLine("    fogAmount = 1.0 - exp2(-8.0 * fogAmount * fogAmount);"); break;
    case 6: text.addLine("    fogAmount = exp2(-8.0 * (1.0 - fogAmount));"); break;
    case 7:
        text.addLine("    fogAmount = 1.0 - fogAmount;");
        text.addLine("    fogAmount = exp2(-8.0 * fogAmount * fogAmount);");
        break;
    default: break;   // linear
    }
    text.addLine("    int fogWeight = int(round(fogAmount * 256.0));");
    text.addLine("    tevPrevious.rgb = (tevPrevious.rgb * (256 - fogWeight) + fogColor.rgb * fogWeight) >> 8;");
}

void writeLogicOpHelp(ShaderTextBuilder& text, const PSKey& key)
{
    if ((key.flags & PSF_LOGIC_HELP) == 0) return;
    const uint32_t logicOperation = bitField(key.flags, PSF_LOGIC_SHIFT, 4);
    if (logicOperation == 0 || logicOperation == 5)
        text.addLine("    tevPrevious = int4(0, 0, 0, 0);");
    else if (logicOperation == 12)
        text.addLine("    tevPrevious = tevPrevious ^ 255;");
    else if (logicOperation == 15 || logicOperation == 10)
        text.addLine("    tevPrevious = int4(255, 255, 255, 255);");
}

void writeColorOutputs(ShaderTextBuilder& text, const PSKey& key)
{
    const char* alphaSource = key.dstAlphaEnable != 0 ? "alphaRef.z" : "tevPrevious.a";
    const bool rgba6Format = key.pixelFormat == 1;
    if (key.flags & PSF_UINT_OUT)
    {
        text.addLine("    int4 integerColor = int4(tevPrevious.rgb, ", alphaSource, ");");
        if (rgba6Format) text.addLine("    integerColor = (integerColor & 252) | (integerColor >> 6);");
        text.addLine("    pixelOutput.targetColor = uint4(integerColor & 255);");
    }
    else
    {
        text.addLine("    int outputAlpha = ", alphaSource, ";");
        if (rgba6Format)
            text.addLine("    pixelOutput.targetColor = float4(float3(tevPrevious.rgb >> 2) / 63.0, float(outputAlpha >> 2) / 63.0);");
        else
            text.addLine("    pixelOutput.targetColor = float4(float3(tevPrevious.rgb) / 255.0, float(outputAlpha) / 255.0);");
    }
    text.addLine("    pixelOutput.secondBlendSource = float4(0.0, 0.0, 0.0, float(tevPrevious.a) / 255.0);");
}

}   // namespace

std::string GeneratePixelShader(const PSKey& key)
{
    const PixelCounts counts{std::min(key.numTexGens, 8u), std::min(key.numIndStages, 4u)};
    const uint32_t stageCount = std::min(key.numTevStages, 16u);
    const bool earlyDepth = (key.flags & PSF_EARLY_Z) != 0 && key.perPixelDepth == 0;

    // The shader's own code first (interface and main), so the helpers it calls can be picked from it.
    ShaderTextBuilder text;
    writePixelInterface(text, key, counts);
    if (earlyDepth) text.addLine(ShaderIsGlsl() ? "layout(early_fragment_tests) in;" : "[earlydepthstencil]");
    text.addLine("PixelOutput ", ShaderIsGlsl() ? "gxPixelMain" : "main", "(PixelInput pixelInput)");
    text.addLine("{");
    text.addLine("    PixelOutput pixelOutput;");
    text.addLine("    float4 interpolatedColor0 = pixelInput.channelColor0;");
    text.addLine("    float4 interpolatedColor1 = pixelInput.channelColor1;");
    if (key.flags & PSF_PIXEL_LIGHTING)
        text.addLine("    PixelLighting(interpolatedColor0, interpolatedColor1, pixelInput.lightingNormal, pixelInput.lightingViewPosition);");
    text.addLine("    int4 tevPrevious = colors[0];");
    text.addLine("    int4 tevColor0 = colors[1];");
    text.addLine("    int4 tevColor1 = colors[2];");
    text.addLine("    int4 tevColor2 = colors[3];");
    text.addLine("    int4 rawTextureColor = int4(0, 0, 0, 0);");
    text.addLine("    int bumpAlpha = 0;");
    text.addLine("    int2 tevCoordinate = int2(0, 0);");
    writeFixedPointCoordinates(text, counts);
    writeIndirectLookups(text, key, counts);
    for (uint32_t stageIndex = 0; stageIndex < stageCount; ++stageIndex)
        writeTevStage(text, key, counts, stageIndex);
    text.addLine("    tevPrevious = tevPrevious & 255;");
    writeAlphaTest(text, key, earlyDepth);
    text.addLine("    if (tevPrevious.a == 1) tevPrevious.a = 0;");
    writeDepthValue(text, key, stageCount);
    writeDither(text, key);
    writeFog(text, key);
    writeLogicOpHelp(text, key);
    writeColorOutputs(text, key);
    text.addLine("    return pixelOutput;");
    text.addLine("}");
    if (ShaderIsGlsl()) writePixelMainGlsl(text, key, counts);
    const std::string shaderCode = text.finish();

    // declarations, then only the helpers the code calls, then the code
    ShaderTextBuilder shader;
    const uint32_t textures = texturesRead(key, counts, stageCount);
    writePixelDeclarations(shader, key, textures);
    shader.addLine(pixelHelpersFor(shaderCode, depthTextureApplies(key, stageCount) ? kPixelHelperIntegerDot4 : 0u));
    shader.addText(shaderCode);
    if (ShaderIsGlsl()) return GlslShader(false, 0, textures, (key.flags & PSF_PIXEL_LIGHTING) != 0, shader.finish());
    return shader.finish();
}

namespace
{

// ============================================================================ vertex shader

// A vertex input the key has: its name in the struct, its type, its element number (gfx.h GfxVtx_*)
struct VertexInputMember
{
    const char* type;
    std::string name;
    uint32_t element;
};

std::vector<VertexInputMember> vertexInputMembers(const VSKey& key)
{
    std::vector<VertexInputMember> members = {{"float3", "objectPosition", 0}};
    if (key.components & VC_NRM) members.push_back({"float3", "objectNormal", 1});
    if (key.components & VC_NBT)
    {
        members.push_back({"float3", "objectBinormal", 2});
        members.push_back({"float3", "objectTangent", 3});
    }
    if (key.components & VC_COL0) members.push_back({"float4", "vertexColor0", 4});
    if (key.components & VC_COL1) members.push_back({"float4", "vertexColor1", 5});
    for (uint32_t coordinateIndex = 0; coordinateIndex < 8; ++coordinateIndex)
        if (key.components & (VC_TEX0 << coordinateIndex))
            members.push_back({"float2", indexedName("textureCoordinate", coordinateIndex), 6 + coordinateIndex});
    members.push_back({"uint3", "matrixIndices", 14});
    return members;
}

// The vertex shader's GLSL interface; as for the pixel shader, main() copies it to and from the
// structs of the shared code (writePixelInterfaceGlsl).
void writeVertexInterfaceGlsl(ShaderTextBuilder& text, const VSKey& key, uint32_t texgenCount)
{
    const std::vector<VertexInputMember> members = vertexInputMembers(key);
    for (const VertexInputMember& member : members)
        text.addLine("layout(location = ", member.element, ") in ", member.type, " in_", member.name, ";");
    text.addText(GlslVertexOutputs(texgenCount));
    text.addLine("struct VertexInput");
    text.addLine("{");
    for (const VertexInputMember& member : members) text.addLine("    ", member.type, " ", member.name, ";");
    text.addLine("};");
    text.addLine("struct VertexOutput");
    text.addLine("{");
    text.addLine("    float4 clipSpacePosition;");
    text.addLine("    float4 channelColor0;");
    text.addLine("    float4 channelColor1;");
    text.addLine("    float4 gxClipPosition;");
    if (g_pixelLighting) text.addLine("    float3 lightingNormal;\n    float3 lightingViewPosition;");
    for (uint32_t coordinateIndex = 0; coordinateIndex < texgenCount; ++coordinateIndex)
        text.addLine("    float3 generatedCoordinate", coordinateIndex, ";");
    if (g_gxClipDistance) text.addLine("    float2 clipDistances;");
    text.addLine("};");
}

void writeVertexMainGlsl(ShaderTextBuilder& text, const VSKey& key, uint32_t texgenCount)
{
    text.addLine("void main()");
    text.addLine("{");
    text.addLine("    VertexInput vertexInput;");
    for (const VertexInputMember& member : vertexInputMembers(key)) text.addLine("    vertexInput.", member.name, " = in_", member.name, ";");
    text.addLine("    VertexOutput vertexOutput = gxVertexMain(vertexInput);");
    text.addLine("    gl_Position = vertexOutput.clipSpacePosition;");
    if (g_shaderLanguage == ShaderLanguage::GlslVulkan) text.addLine("    gl_PointSize = 1.0;");   // (Vulkan's points need one)
    text.addLine("    outChannelColor0 = vertexOutput.channelColor0;");
    text.addLine("    outChannelColor1 = vertexOutput.channelColor1;");
    text.addLine("    outGxClipPosition = vertexOutput.gxClipPosition;");
    if (g_pixelLighting)
    {
        text.addLine("    outLightingNormal = vertexOutput.lightingNormal;");
        text.addLine("    outLightingViewPosition = vertexOutput.lightingViewPosition;");
    }
    for (uint32_t coordinateIndex = 0; coordinateIndex < texgenCount; ++coordinateIndex)
        text.addLine("    outGeneratedCoordinate", coordinateIndex, " = vertexOutput.generatedCoordinate", coordinateIndex, ";");
    if (g_gxClipDistance)
    {
        text.addLine("    gl_ClipDistance[0] = vertexOutput.clipDistances.x;");
        text.addLine("    gl_ClipDistance[1] = vertexOutput.clipDistances.y;");
    }
    text.addLine("}");
}

void writeVertexInterface(ShaderTextBuilder& text, const VSKey& key, uint32_t texgenCount)
{
    if (ShaderIsGlsl())
    {
        writeVertexInterfaceGlsl(text, key, texgenCount);
        return;
    }
    text.addLine("struct VertexInput");
    text.addLine("{");
    text.addLine("    float3 objectPosition : POSITION;");
    if (key.components & VC_NRM) text.addLine("    float3 objectNormal : NORMAL;");
    if (key.components & VC_NBT)
    {
        text.addLine("    float3 objectBinormal : BINORMAL;");
        text.addLine("    float3 objectTangent : TANGENT;");
    }
    if (key.components & VC_COL0) text.addLine("    float4 vertexColor0 : COLOR0;");
    if (key.components & VC_COL1) text.addLine("    float4 vertexColor1 : COLOR1;");
    for (uint32_t coordinateIndex = 0; coordinateIndex < 8; ++coordinateIndex)
        if (key.components & (VC_TEX0 << coordinateIndex))
            text.addLine("    float2 textureCoordinate", coordinateIndex, " : TEXCOORD", coordinateIndex, ";");
    text.addLine("    uint3 matrixIndices : BLENDINDICES;");
    text.addLine("};");
    text.addLine("struct VertexOutput");
    text.addLine("{");
    text.addLine("    float4 clipSpacePosition : SV_Position;");
    text.addLine("    float4 channelColor0 : COLOR0;");
    text.addLine("    float4 channelColor1 : COLOR1;");
    text.addLine("    float4 gxClipPosition : TEXCOORD8;");
    if (g_pixelLighting)
    {
        text.addLine("    float3 lightingNormal : TEXCOORD9;");
        text.addLine("    float3 lightingViewPosition : TEXCOORD10;");
    }
    for (uint32_t coordinateIndex = 0; coordinateIndex < texgenCount; ++coordinateIndex)
        text.addLine("    float3 generatedCoordinate", coordinateIndex, " : TEXCOORD", coordinateIndex, ";");
    if (g_gxClipDistance) text.addLine("    float2 clipDistances : SV_ClipDistance0;");
    text.addLine("};");
}

// The helpers a vertex shader may call, each after the helpers it calls itself (see helpersCalledBy).
const HelperFunction kVertexHelpers[] = {
    {"nrow", SHARED_NROW_HLSL, true},
    {"xf3", SHARED_XF3_HLSL, true},
    {"xrow", SHARED_XROW_HLSL, true},
    {"xfu", SHARED_XFU_HLSL, true},
    {"isNaN", SHARED_ISNAN_HLSL, true},
    {"pick4", SHARED_PICK4_HLSL, true},
};

const HelperFunction kVertexHelpersGlsl[] = {
    {"nrow", SHARED_NROW_GLSL, true},
    {"xf3", SHARED_XF3_HLSL, true},
    {"xrow", SHARED_XROW_GLSL, true},
    {"xfu", SHARED_XFU_GLSL, true},
    {"isNaN", SHARED_ISNAN_HLSL, true},
    {"pick4", SHARED_PICK4_HLSL, true},
};

// The XF buffer, the helpers `shaderCode` calls and the constant block.
void writeVertexDeclarations(ShaderTextBuilder& text, const std::string& shaderCode)
{
    text.addLine("// GX vertex shader, specialised for one transform and lighting state");
    if (ShaderIsGlsl())
    {
        text.addLine(GlslXfBuffer(true), helpersCalledBy(shaderCode, kVertexHelpersGlsl, std::size(kVertexHelpersGlsl), 0u));
        text.addLine(GlslConstantBlock(true, "VertexConstants"));
    }
    else
    {
        text.addLine(SHARED_VERTEX_XF_BUFFER_HLSL, helpersCalledBy(shaderCode, kVertexHelpers, std::size(kVertexHelpers), 0u));
        text.addLine("cbuffer VertexConstants : register(b0)");
    }
    text.addLine("{");
    text.addLine(ShaderIsGlsl() ? "    float4 proj[4];" : "    row_major float4x4 proj;");   // (GLSL: the matrix's rows)
    text.addLine("    float4 depth;");
    text.addLine("    int4 materials[4];");
    text.addLine("    float4 pixelOffset;");
    text.addLine("    float4 missingColor;");
    text.addLine("    float4 cachedNormal;");
    text.addLine("    float4 cachedTangent;");
    text.addLine("    float4 cachedBinormal;");
    text.addLine("    float4 linePt;");
    text.addLine("    int4 linePtTex;");
    text.addLine("    float4 vertexRound;");
    text.addLine("};");
}

void writeVertexTransforms(ShaderTextBuilder& text, const VSKey& key)
{
    const bool hasNormal = (key.components & VC_NRM) != 0;
    const bool hasNbt = (key.components & VC_NBT) != 0;
    text.addLine("    uint positionRow = vertexInput.matrixIndices.x & 255u;");
    text.addLine("    float4 objectPosition = float4(vertexInput.objectPosition, 1.0);");
    text.addLine("    float4 viewPosition = float4(dot(xrow(positionRow), objectPosition), dot(xrow(positionRow + 1u), objectPosition), "
                 "dot(xrow(positionRow + 2u), objectPosition), 1.0);");
    if (hasNormal)
        text.addLine("    float3 rawNormal = vertexInput.objectNormal;");
    else
        text.addLine("    float3 rawNormal = ", ShaderIsGlsl() ? "any(notEqual(cachedNormal.xyz, float3(0.0, 0.0, 0.0)))" : "any(cachedNormal.xyz != 0.0)",
                     " ? cachedNormal.xyz : float3(0.0, 0.0, 1.0);");
    text.addLine("    float3 rawTangent = ", hasNbt ? "vertexInput.objectTangent" : "cachedTangent.xyz", ";");
    text.addLine("    float3 rawBinormal = ", hasNbt ? "vertexInput.objectBinormal" : "cachedBinormal.xyz", ";");
    text.addLine("    uint normalMatrixWord = 256u + 3u * (positionRow & 31u);");
    text.addLine("    float3 normalRow0 = nrow(normalMatrixWord);");
    text.addLine("    float3 normalRow1 = nrow(normalMatrixWord + 3u);");
    text.addLine("    float3 normalRow2 = nrow(normalMatrixWord + 6u);");
    text.addLine("    float3 transformedNormal = normalize(float3(dot(normalRow0, rawNormal), dot(normalRow1, rawNormal), dot(normalRow2, rawNormal)));");
    text.addLine("    float3 transformedTangent = float3(dot(normalRow0, rawTangent), dot(normalRow1, rawTangent), dot(normalRow2, rawTangent));");
    text.addLine("    float3 transformedBinormal = float3(dot(normalRow0, rawBinormal), dot(normalRow1, rawBinormal), dot(normalRow2, rawBinormal));");
}

// One light's contribution to a lighting channel (L3 with L4), written for one register: only the
// register's attenuation function and diffuse function, with the light's XF words as literals. The
// operations and their order are those of kGxLightingHLSL's lightFactor and lightColor, so the
// result has the same bits as the general function gives for this register.
void writeLightContribution(ShaderTextBuilder& text, const std::string& sumName, uint32_t lightingRegister, uint32_t lightIndex, bool alphaPart)
{
    const uint32_t diffuseFunction = bitField(lightingRegister, 7, 2);
    const uint32_t attenuationFunction = bitField(lightingRegister, 9, 2);
    const uint32_t lightWord = 0x300 + 16 * lightIndex;   // the light's block in the packed XF buffer (2.6)
    auto xfWord = [lightWord](uint32_t offset) { return std::to_string(lightWord + offset) + "u"; };

    text.addLine("    {   // light ", lightIndex, alphaPart ? ", alpha" : ", colour");
    if (attenuationFunction == 1)   // specular
    {
        text.addLine("        float3 lightDirection = normalize(xf3(", xfWord(10), ") - viewPosition.xyz);");
        text.addLine("        float attenuation = (dot(transformedNormal, lightDirection) >= 0.0) ? max(0.0, dot(transformedNormal, xf3(", xfWord(13),
                     "))) : 0.0;");
        text.addLine("        float3 cosineTerms = xf3(", xfWord(4), ");");
        text.addLine("        float3 distanceTerms = ", diffuseFunction == 0 ? "xf3(" + xfWord(7) + ")" : "normalize(xf3(" + xfWord(7) + "))", ";");
        text.addLine("        attenuation = max(0.0, dot(cosineTerms, float3(1.0, attenuation, attenuation * attenuation))) / "
                     "dot(distanceTerms, float3(1.0, attenuation, attenuation * attenuation));");
    }
    else if (attenuationFunction == 3)   // spot
    {
        text.addLine("        float3 lightDirection = xf3(", xfWord(10), ") - viewPosition.xyz;");
        text.addLine("        float squaredDistance = dot(lightDirection, lightDirection);");
        text.addLine("        float lightDistance = sqrt(squaredDistance);");
        text.addLine("        lightDirection = lightDirection / lightDistance;");
        text.addLine("        float attenuation = max(0.0, dot(lightDirection, xf3(", xfWord(13), ")));");
        const char* const readOpen = ShaderIsGlsl() ? "xfWord(" : "xf[";
        const char* const readClose = ShaderIsGlsl() ? ")" : "]";
        text.addLine("        attenuation = max(0.0, ", readOpen, xfWord(4), readClose, " + ", readOpen, xfWord(5), readClose, " * attenuation + ",
                     readOpen, xfWord(6), readClose, " * attenuation * attenuation) / dot(xf3(", xfWord(7), "), float3(1.0, lightDistance, squaredDistance));");
    }
    else   // none or directional: no attenuation; the direction matters only to a diffuse function
    {
        text.addLine("        float attenuation = 1.0;");
        if (diffuseFunction != 0)
        {
            // (a light exactly on the vertex: the zero vector has no direction, and HLSL's normalize of it is NaN,
            // which `length(..) == 0.0` never catches, so the zero test comes first)
            text.addLine("        float3 lightDirection = xf3(", xfWord(10), ") - viewPosition.xyz;");
            text.addLine("        if (dot(lightDirection, lightDirection) == 0.0) lightDirection = transformedNormal;");
            text.addLine("        else lightDirection = normalize(lightDirection);");
        }
    }
    if (diffuseFunction == 0)
        text.addLine("        float lightFactor = attenuation;");
    else if (diffuseFunction == 2)
        text.addLine("        float lightFactor = attenuation * max(0.0, dot(lightDirection, transformedNormal));");
    else   // 1, and 3 which acts as 1
        text.addLine("        float lightFactor = attenuation * dot(lightDirection, transformedNormal);");
    text.addLine("        uint lightColorWord = xfu(", xfWord(3), ");");
    text.addLine("        int4 lightColorValue = int4(lightColorWord >> 24, (lightColorWord >> 16) & 255u, (lightColorWord >> 8) & 255u, "
                 "lightColorWord & 255u);");
    if (alphaPart)
        text.addLine("        ", sumName, ".a += ", toIntText("int"), "(round(lightFactor * float(lightColorValue.a)));");
    else
        text.addLine("        ", sumName, ".rgb += ", toIntText("int3"), "(round(lightFactor * float3(lightColorValue.rgb)));");
    text.addLine("    }");
}

// The lights a channel register enables: bits 2..5 for lights 0..3, bits 11..14 for lights 4..7.
uint32_t enabledLights(uint32_t lightingRegister)
{
    return bitField(lightingRegister, 2, 4) | (bitField(lightingRegister, 11, 4) << 4);
}

// One lighting channel (L1-L5) written for the key's colour and alpha registers (C3e addendum 4,
// A8): the material and ambient sources the registers pick, then only the lights their masks enable.
// Same steps in the same order as kGxLightingHLSL's lighting(); the result goes to litColor<n>.
void writeLightingChannel(ShaderTextBuilder& text, uint32_t channelIndex, uint32_t colorRegister, uint32_t alphaRegister)
{
    const std::string baseName = indexedName("baseColor", channelIndex);
    const std::string materialName = indexedName("channelMaterial", channelIndex);
    const std::string sumName = indexedName("lightSum", channelIndex);
    const std::string materialConstant = "materials[" + std::to_string(2 + channelIndex) + "]";
    const std::string ambientConstant = "materials[" + std::to_string(channelIndex) + "]";
    const std::string baseAsBytes = "int4(round(" + baseName + " * 255.0))";
    const std::string baseAlphaAsByte = "int(round(" + baseName + ".w * 255.0))";
    const bool colorMaterialFromVertex = (colorRegister & 1) != 0;
    const bool alphaMaterialFromVertex = (alphaRegister & 1) != 0;
    const bool colorLightingOn = (colorRegister & 2) != 0;
    const bool alphaLightingOn = (alphaRegister & 2) != 0;

    text.addLine("    // lighting channel ", channelIndex, ": colour register ", hexadecimalLiteral(colorRegister), ", alpha register ",
                 hexadecimalLiteral(alphaRegister));
    // L1 material and L2 accumulator start
    text.addLine("    int4 ", materialName, " = ", colorMaterialFromVertex ? baseAsBytes : materialConstant, ";");
    text.addLine("    int4 ", sumName, " = ",
                 colorLightingOn ? ((colorRegister & 0x40) ? baseAsBytes : ambientConstant) : std::string("int4(255, 255, 255, 255)"), ";");
    if (alphaMaterialFromVertex != colorMaterialFromVertex)
        text.addLine("    ", materialName, ".w = ", alphaMaterialFromVertex ? baseAlphaAsByte : materialConstant + ".w", ";");
    text.addLine("    ", sumName, ".w = ", alphaLightingOn ? ((alphaRegister & 0x40) ? baseAlphaAsByte : ambientConstant + ".w") : std::string("255"), ";");
    // L3: the colour register's lights, then the alpha register's
    for (uint32_t lightIndex = 0; lightIndex < 8; ++lightIndex)
        if (colorLightingOn && ((enabledLights(colorRegister) >> lightIndex) & 1u))
            writeLightContribution(text, sumName, colorRegister, lightIndex, false);
    for (uint32_t lightIndex = 0; lightIndex < 8; ++lightIndex)
        if (alphaLightingOn && ((enabledLights(alphaRegister) >> lightIndex) & 1u))
            writeLightContribution(text, sumName, alphaRegister, lightIndex, true);
    // L5
    text.addLine("    ", sumName, " = clamp(", sumName, ", 0, 255);");
    text.addLine("    float4 litColor", channelIndex, " = float4((", materialName, " * (", sumName, " + (", sumName, " >> 7))) >> 8) / 255.0;");
}

// Which lit channel colours the shader reads: the outputs (unless the pixel shader lights) and the
// colour texgens (type 2 reads channel 0, types 3 and up channel 1).
void litChannelsRead(const VSKey& key, uint32_t texgenCount, bool& readsChannel0, bool& readsChannel1)
{
    readsChannel0 = !g_pixelLighting && key.numColorChans >= 1;
    readsChannel1 = !g_pixelLighting && key.numColorChans >= 2;
    for (uint32_t texgenIndex = 0; texgenIndex < texgenCount; ++texgenIndex)
    {
        const uint32_t texgenType = bitField(key.texMtxInfo[texgenIndex], 4, 3);
        if (texgenType == 2) readsChannel0 = true;
        if (texgenType >= 3) readsChannel1 = true;
    }
}

void writeChannelColors(ShaderTextBuilder& text, const VSKey& key, uint32_t texgenCount)
{
    const bool hasColor0 = (key.components & VC_COL0) != 0;
    const bool hasColor1 = (key.components & VC_COL1) != 0;
    const char* baseColor0Text = hasColor0 ? "vertexInput.vertexColor0" : (hasColor1 ? "vertexInput.vertexColor1" : "missingColor");
    const char* baseColor1Text = (hasColor0 && hasColor1) ? "vertexInput.vertexColor1" : "missingColor";
    text.addLine("    float4 baseColor0 = ", baseColor0Text, ";");
    text.addLine("    float4 baseColor1 = ", baseColor1Text, ";");
    // a channel nothing reads is left out (the compiler would drop it anyway, after reading it)
    bool readsChannel0 = false, readsChannel1 = false;
    litChannelsRead(key, texgenCount, readsChannel0, readsChannel1);
    if (readsChannel0) writeLightingChannel(text, 0, key.chan[0], key.chan[2]);
    if (readsChannel1) writeLightingChannel(text, 1, key.chan[1], key.chan[3]);
    if (g_pixelLighting)
    {
        // the pixel shader lights the unlit colours
        text.addLine("    vertexOutput.channelColor0 = baseColor0;");
        text.addLine("    vertexOutput.channelColor1 = baseColor1;");
        text.addLine("    vertexOutput.lightingNormal = transformedNormal;");
        text.addLine("    vertexOutput.lightingViewPosition = viewPosition.xyz;");
    }
    else
    {
        text.addLine("    vertexOutput.channelColor0 = ", key.numColorChans == 0 ? "float4(0.0, 0.0, 0.0, 0.0)" : "litColor0", ";");
        text.addLine("    vertexOutput.channelColor1 = ", key.numColorChans < 2 ? "float4(0.0, 0.0, 0.0, 0.0)" : "litColor1", ";");
    }
}

void writeTexgen(ShaderTextBuilder& text, const VSKey& key, uint32_t texgenIndex)
{
    static const char* const kMatrixIndexComponents[3] = {"x", "y", "z"};
    const uint32_t texgenWord = key.texMtxInfo[texgenIndex];
    const bool projectionStq = bitField(texgenWord, 1, 1) != 0;
    const bool inputFormAbc1 = bitField(texgenWord, 2, 1) != 0;
    const uint32_t texgenType = bitField(texgenWord, 4, 3);
    const uint32_t sourceRow = bitField(texgenWord, 7, 5);
    const uint32_t embossSource = bitField(texgenWord, 12, 3);
    const uint32_t embossLightIndex = bitField(texgenWord, 15, 3);
    const std::string resultName = indexedName("texgenResult", texgenIndex);

    text.addLine("    // texgen ", texgenIndex);
    if (texgenType == 0)
    {
        const std::string sourceName = indexedName("texgenSource", texgenIndex);
        const std::string matrixRowName = indexedName("textureMatrixRow", texgenIndex);
        text.addLine("    float4 ", sourceName, " = float4(0.0, 0.0, 1.0, 1.0);");
        if (sourceRow == 0)
            text.addLine("    ", sourceName, ".xyz = vertexInput.objectPosition;");
        else if (sourceRow == 1 && (key.components & VC_NRM))
            text.addLine("    ", sourceName, ".xyz = vertexInput.objectNormal;");
        else if (sourceRow == 3 && (key.components & VC_NBT))
            text.addLine("    ", sourceName, ".xyz = vertexInput.objectTangent;");
        else if (sourceRow == 4 && (key.components & VC_NBT))
            text.addLine("    ", sourceName, ".xyz = vertexInput.objectBinormal;");
        else if (sourceRow >= 5 && sourceRow <= 12 && (key.components & (VC_TEX0 << (sourceRow - 5))))
            text.addLine("    ", sourceName, " = float4(vertexInput.textureCoordinate", sourceRow - 5, ", 1.0, 1.0);");
        if (!inputFormAbc1) text.addLine("    ", sourceName, ".z = 1.0;");
        text.addLine("    if (isNaN(", sourceName, ".x)) ", sourceName, ".x = 1.0;");
        text.addLine("    if (isNaN(", sourceName, ".y)) ", sourceName, ".y = 1.0;");
        text.addLine("    if (isNaN(", sourceName, ".z)) ", sourceName, ".z = 1.0;");

        const uint32_t matrixByte = texgenIndex + 1;
        text.addLine("    uint ", matrixRowName, " = (vertexInput.matrixIndices.", kMatrixIndexComponents[matrixByte / 4], " >> ",
                     (matrixByte % 4) * 8, "u) & 255u;");
        text.addLine("    float3 ", resultName, " = float3(dot(xrow(", matrixRowName, "), ", sourceName, "), dot(xrow(", matrixRowName, " + 1u), ",
                     sourceName, "), ", projectionStq ? "dot(xrow(" + matrixRowName + " + 2u), " + sourceName + ")" : std::string("1.0"), ");");

        if (key.dualTex & 1)
        {
            const uint32_t postWord = key.postMtxInfo[texgenIndex];
            const uint32_t postRow0 = bitField(postWord, 0, 6);
            const uint32_t postRow1 = (postRow0 + 1) & 63;
            const uint32_t postRow2 = (postRow0 + 2) & 63;
            const std::string postInputName = indexedName("postTransformInput", texgenIndex);
            if (bitField(postWord, 8, 1)) text.addLine("    ", resultName, " = normalize(", resultName, ");");
            text.addLine("    float4 ", postInputName, " = float4(", resultName, ", 1.0);");
            // the post-transform rows sit 128 rows into the packed XF buffer
            text.addLine("    ", resultName, " = float3(dot(xrow(", 128 + postRow0, "u), ", postInputName, "), dot(xrow(", 128 + postRow1, "u), ",
                         postInputName, "), dot(xrow(", 128 + postRow2, "u), ", postInputName, "));");
        }
        text.addLine("    if (", resultName, ".z == 0.0) ", resultName, ".xy = clamp(", resultName, ".xy / 2.0, -1.0, 1.0);");
    }
    else if (texgenType == 1)
    {
        const std::string directionName = indexedName("embossLightDirection", texgenIndex);
        const std::string earlierSource =
            texgenIndex == 0 ? std::string("float3(0.0, 0.0, 0.0)") : indexedName("texgenResult", embossSource < texgenIndex ? embossSource : 0);
        text.addLine("    float3 ", directionName, " = normalize(xf3(", 0x300 + 16 * embossLightIndex + 10, "u) - viewPosition.xyz);");
        text.addLine("    float3 ", resultName, " = ", earlierSource, " + float3(dot(", directionName, ", transformedTangent), dot(", directionName,
                     ", transformedBinormal), 0.0);");
    }
    else
    {
        const char* litName = texgenType == 2 ? "litColor0" : "litColor1";
        text.addLine("    float3 ", resultName, " = float3(", litName, ".x, ", litName, ".y, 1.0);");
    }
}

void writeProjectionAndExpansion(ShaderTextBuilder& text, uint32_t texgenCount)
{
    if (ShaderIsGlsl())   // (the rows' dot products, as Direct3D's compilers write the product)
        text.addLine("    float4 clipPosition = float4(dot(proj[0], viewPosition), dot(proj[1], viewPosition), dot(proj[2], viewPosition), "
                     "dot(proj[3], viewPosition));");
    else
        text.addLine("    float4 clipPosition = mul(proj, float4(viewPosition.xyz, 1.0));");
    text.addLine("    uint expansionBits = vertexInput.matrixIndices.z >> 8;");
    text.addLine("    if ((expansionBits & 12u) != 0u)");
    text.addLine("    {");
    text.addLine("        bool isLine = (expansionBits & 4u) != 0u;");
    text.addLine("        bool isPoint = (expansionBits & 8u) != 0u;");
    text.addLine("        bool rightCorner = (expansionBits & 1u) != 0u;");
    text.addLine("        bool bottomCorner = (expansionBits & 2u) != 0u;");
    text.addLine("        float sideSign = rightCorner ? 1.0 : -1.0;");
    text.addLine("        float2 expansionOffset;");
    text.addLine("        if (isLine)");
    text.addLine("            expansionOffset = (expansionBits & 16u) != 0u ? float2(sideSign * linePt.z / linePt.x, 0.0) : "
                 "float2(0.0, sideSign * -linePt.z / linePt.y);");
    text.addLine("        else");
    text.addLine("            expansionOffset = float2(sideSign, bottomCorner ? -1.0 : 1.0) * linePt.ww / linePt.xy;");
    text.addLine("        clipPosition.xy = clipPosition.xy + expansionOffset * clipPosition.w;");
    for (uint32_t texgenIndex = 0; texgenIndex < texgenCount; ++texgenIndex)
    {
        const std::string resultName = indexedName("texgenResult", texgenIndex);
        const uint32_t coordinateMask = 1u << texgenIndex;
        text.addLine("        if (isLine && rightCorner && linePtTex.z != 0 && (linePtTex.x & ", coordinateMask, ") != 0)");
        text.addLine("            ", resultName, ".x = ", resultName, ".x + 1.0 / float(linePtTex.z);");
        text.addLine("        if (isPoint && linePtTex.w != 0 && (linePtTex.y & ", coordinateMask, ") != 0)");
        text.addLine("            ", resultName, ".xy = ", resultName, ".xy + float2(rightCorner ? 1.0 / float(linePtTex.w) : 0.0, ",
                     "bottomCorner ? 1.0 / float(linePtTex.w) : 0.0);");
    }
    text.addLine("    }");
    text.addLine("    vertexOutput.gxClipPosition = clipPosition;");
    for (uint32_t texgenIndex = 0; texgenIndex < texgenCount; ++texgenIndex)
        text.addLine("    vertexOutput.generatedCoordinate", texgenIndex, " = texgenResult", texgenIndex, ";");
}

void writeDepthAndPosition(ShaderTextBuilder& text)
{
    // 0x3F7FFFFE is the single-precision value of 1 - 2^-23
    text.addLine("    clipPosition.z = clipPosition.z * asfloat(0x3F7FFFFEu);");
    if (g_gxClipDistance) text.addLine("    vertexOutput.clipDistances = float2(clipPosition.z + clipPosition.w, -clipPosition.z);");
    text.addLine("    clipPosition.z = clipPosition.w * depth.x + clipPosition.z * depth.y;");
    text.addLine("    clipPosition.xy = clipPosition.xy * depth.zw;");
    text.addLine("    clipPosition.xy = clipPosition.xy + pixelOffset.xy * clipPosition.w;");
    text.addLine("    if (vertexRound.x != 0.0 && clipPosition.w == 1.0)");
    text.addLine("    {");
    text.addLine("        float2 halfViewportSize = vertexRound.yz * 0.5;");
    text.addLine("        clipPosition.xy = round((clipPosition.xy + 1.0) * halfViewportSize) / halfViewportSize - 1.0;");
    text.addLine("    }");
    text.addLine("    clipPosition.x = clipPosition.x + pixelOffset.z * (clipPosition.w - pixelOffset.w);");
    text.addLine("    vertexOutput.clipSpacePosition = clipPosition;");
}

}   // namespace

std::string GenerateVertexShader(const VSKey& key)
{
    const uint32_t texgenCount = std::min(key.numTexGens, 8u);
    // The shader's own code first (interface and main), so the helpers it calls can be picked from it.
    ShaderTextBuilder text;
    writeVertexInterface(text, key, texgenCount);
    text.addLine("VertexOutput ", ShaderIsGlsl() ? "gxVertexMain" : "main", "(VertexInput vertexInput)");
    text.addLine("{");
    text.addLine("    VertexOutput vertexOutput;");
    writeVertexTransforms(text, key);
    writeChannelColors(text, key, texgenCount);
    for (uint32_t texgenIndex = 0; texgenIndex < texgenCount; ++texgenIndex)
        writeTexgen(text, key, texgenIndex);
    writeProjectionAndExpansion(text, texgenCount);
    writeDepthAndPosition(text);
    text.addLine("    return vertexOutput;");
    text.addLine("}");
    if (ShaderIsGlsl()) writeVertexMainGlsl(text, key, texgenCount);
    const std::string shaderCode = text.finish();

    ShaderTextBuilder shader;
    writeVertexDeclarations(shader, shaderCode);
    shader.addText(shaderCode);
    if (ShaderIsGlsl())
    {
        uint32_t inputs = 0;
        for (const VertexInputMember& member : vertexInputMembers(key)) inputs |= 1u << member.element;
        return GlslShader(true, inputs, 0, true, shader.finish());
    }
    return shader.finish();
}
