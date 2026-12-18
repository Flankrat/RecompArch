// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Ported to RecompArch from Dolphin 44f6a70 VideoCommon/TextureDecoder_Generic.cpp and
// TextureDecoder_Common.cpp: the generic (C++) decoder for every GX texture format and its size
// and block helpers (the decoder functions unchanged; the 4-space indentation of this tree; our
// own types; no overlay or XFB path; decoding odd sizes through a block-aligned buffer; the
// output and the palette taken from our callers: see GXTex_Decode). The EFB copy encoder at the
// end follows the tile encoders of VideoCommon/TextureConversionShader.cpp
// (GenerateEncodingShader and the Write*Encoder functions) on the CPU. Modified for RecompArch
// (used here under GPL-2.0-or-later; see CREDITS.md).
#include "texture_decode.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <numeric>
#include <vector>

// The decoder reads the big-endian data as host 16-bit values and swaps them where Dolphin does
// (Common::swap16), so it is for a little-endian host
static_assert(std::endian::native == std::endian::little, "the texture decoder needs a little-endian host");

// Dolphin's CommonTypes.h names
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;

// Dolphin's Common::swap16
static inline u16 swap16(u16 v)
{
    return (u16)((v >> 8) | (v << 8));
}

// ---- VideoCommon/LookUpTables.h --------------------------------------------------------------

constexpr u8 Convert3To8(u8 v)
{
    // Swizzle bits: 00000123 -> 12312312
    return (v << 5) | (v << 2) | (v >> 1);
}

constexpr u8 Convert4To8(u8 v)
{
    // Swizzle bits: 00001234 -> 12341234
    return (v << 4) | v;
}

constexpr u8 Convert5To8(u8 v)
{
    // Swizzle bits: 00012345 -> 12345123
    return (v << 3) | (v >> 2);
}

constexpr u8 Convert6To8(u8 v)
{
    // Swizzle bits: 00123456 -> 12345612
    return (v << 2) | (v >> 4);
}

// ---- VideoCommon/TextureDecoder_Util.h -------------------------------------------------------

struct DXTBlock
{
    u16 color1;
    u16 color2;
    u8 lines[4];
};

constexpr u32 MakeRGBA(int r, int g, int b, int a)
{
    return (a << 24) | (b << 16) | (g << 8) | r;
}

constexpr int DXTBlend(int v1, int v2)
{
    // 3/8 blend, which is close to 1/3
    return ((v1 * 3 + v2 * 5) >> 3);
}

// ---- VideoCommon/TextureDecoder.h ------------------------------------------------------------

// Dolphin's TextureFormat, TLUTFormat and EFBCopyFormat (the values of the GX registers); our
// callers hold the texture formats as the TF_ numbers of texture_decode.h
enum class TextureFormat
{
    I4 = TF_I4,
    I8 = TF_I8,
    IA4 = TF_IA4,
    IA8 = TF_IA8,
    RGB565 = TF_RGB565,
    RGB5A3 = TF_RGB5A3,
    RGBA8 = TF_RGBA8,
    C4 = TF_C4,
    C8 = TF_C8,
    C14X2 = TF_C14X2,
    CMPR = TF_CMPR,
};

enum class TLUTFormat
{
    IA8 = 0x0,
    RGB565 = 0x1,
    RGB5A3 = 0x2,
};

enum class EFBCopyFormat
{
    R4 = 0x0,  // R4, I4, Z4
    R8_0x1 = 0x1,  // R8, I8, Z8H (?)
    RA4 = 0x2,  // RA4, IA4
    RA8 = 0x3,  // RA8, IA8
    RGB565 = 0x4,
    RGB5A3 = 0x5,
    RGBA8 = 0x6,  // RGBA8, Z24
    A8 = 0x7,
    R8 = 0x8,   // R8, I8, Z8H
    G8 = 0x9,   // G8, Z8M
    B8 = 0xA,   // B8, Z8L
    RG8 = 0xB,  // RG8, Z16R (Note: G and R are reversed)
    GB8 = 0xC,  // GB8, Z16L
};

static inline bool IsColorIndexed(TextureFormat format)
{
    return format == TextureFormat::C4 || format == TextureFormat::C8 || format == TextureFormat::C14X2;
}

static inline bool IsValidTextureFormat(u32 format)
{
    return format <= (u32)TextureFormat::RGBA8 || format == (u32)TextureFormat::C4 || format == (u32)TextureFormat::C8 ||
           format == (u32)TextureFormat::C14X2 || format == (u32)TextureFormat::CMPR;
}

// ---- VideoCommon/TextureDecoder_Common.cpp ---------------------------------------------------

// (Dolphin's PanicAlertFmt for a format that doesn't exist gives its defaults here: 1 nibble,
// blocks of 8 x 4)
static int TexDecoder_GetTexelSizeInNibbles(TextureFormat format)
{
    switch (format)
    {
    // 4-bit formats
    case TextureFormat::I4:
    case TextureFormat::C4:
        return 1;
    // 8-bit formats
    case TextureFormat::I8:
    case TextureFormat::IA4:
    case TextureFormat::C8:
        return 2;
    // 16-bit formats
    case TextureFormat::IA8:
    case TextureFormat::RGB565:
    case TextureFormat::RGB5A3:
    case TextureFormat::C14X2:
        return 4;
    // 32-bit formats
    case TextureFormat::RGBA8:
        return 8;
    // Compressed format
    case TextureFormat::CMPR:
        return 1;
    default:
        return 1;
    }
}

static int TexDecoder_GetTextureSizeInBytes(int width, int height, TextureFormat format)
{
    return (width * height * TexDecoder_GetTexelSizeInNibbles(format)) / 2;
}

static int TexDecoder_GetBlockWidthInTexels(TextureFormat format)
{
    switch (format)
    {
    // 4-bit formats
    case TextureFormat::I4:
    case TextureFormat::C4:
        return 8;
    // 8-bit formats
    case TextureFormat::I8:
    case TextureFormat::IA4:
    case TextureFormat::C8:
        return 8;
    // 16-bit formats
    case TextureFormat::IA8:
    case TextureFormat::RGB565:
    case TextureFormat::RGB5A3:
    case TextureFormat::C14X2:
        return 4;
    // 32-bit formats
    case TextureFormat::RGBA8:
        return 4;
    // Compressed format
    case TextureFormat::CMPR:
        return 8;
    default:
        return 8;
    }
}

static int TexDecoder_GetBlockHeightInTexels(TextureFormat format)
{
    switch (format)
    {
    // 4-bit formats
    case TextureFormat::I4:
    case TextureFormat::C4:
        return 8;
    // 8-bit formats
    case TextureFormat::I8:
    case TextureFormat::IA4:
    case TextureFormat::C8:
        return 4;
    // 16-bit formats
    case TextureFormat::IA8:
    case TextureFormat::RGB565:
    case TextureFormat::RGB5A3:
    case TextureFormat::C14X2:
        return 4;
    // 32-bit formats
    case TextureFormat::RGBA8:
        return 4;
    // Compressed format
    case TextureFormat::CMPR:
        return 8;
    default:
        return 4;
    }
}

// Get the "in memory" texture format of an EFB copy's format.
// With the exception of c4/c8/c14 paletted texture formats (which are handled elsewhere)
// this is the format the game should be using when it is drawing an EFB copy back.
static TextureFormat TexDecoder_GetEFBCopyBaseFormat(EFBCopyFormat format)
{
    switch (format)
    {
    case EFBCopyFormat::R4:
        return TextureFormat::I4;
    case EFBCopyFormat::A8:
    case EFBCopyFormat::R8_0x1:
    case EFBCopyFormat::R8:
    case EFBCopyFormat::G8:
    case EFBCopyFormat::B8:
        return TextureFormat::I8;
    case EFBCopyFormat::RA4:
        return TextureFormat::IA4;
    case EFBCopyFormat::RA8:
    case EFBCopyFormat::RG8:
    case EFBCopyFormat::GB8:
        return TextureFormat::IA8;
    case EFBCopyFormat::RGB565:
        return TextureFormat::RGB565;
    case EFBCopyFormat::RGB5A3:
        return TextureFormat::RGB5A3;
    case EFBCopyFormat::RGBA8:
        return TextureFormat::RGBA8;
    }
    return TextureFormat::I4;   // (not reached: the caller checks the copy format)
}

// ---- VideoCommon/TextureDecoder_Generic.cpp --------------------------------------------------

// GameCube/Wii texture decoder

// Decodes all known GameCube/Wii texture formats.
// by ector

static inline u32 DecodePixel_IA8(u16 val)
{
    int a = val & 0xFF;
    int i = val >> 8;
    return i | (i << 8) | (i << 16) | (a << 24);
}

static inline u32 DecodePixel_RGB565(u16 val)
{
    int r, g, b, a;
    r = Convert5To8((val >> 11) & 0x1f);
    g = Convert6To8((val >> 5) & 0x3f);
    b = Convert5To8((val) & 0x1f);
    a = 0xFF;
    return r | (g << 8) | (b << 16) | (a << 24);
}

static inline u32 DecodePixel_RGB5A3(u16 val)
{
    int r, g, b, a;
    if ((val & 0x8000))
    {
        r = Convert5To8((val >> 10) & 0x1f);
        g = Convert5To8((val >> 5) & 0x1f);
        b = Convert5To8((val) & 0x1f);
        a = 0xFF;
    }
    else
    {
        a = Convert3To8((val >> 12) & 0x7);
        r = Convert4To8((val >> 8) & 0xf);
        g = Convert4To8((val >> 4) & 0xf);
        b = Convert4To8((val) & 0xf);
    }
    return r | (g << 8) | (b << 16) | (a << 24);
}

static inline u32 DecodePixel_Paletted(u16 pixel, TLUTFormat tlutfmt)
{
    switch (tlutfmt)
    {
    case TLUTFormat::IA8:
        return DecodePixel_IA8(pixel);
    case TLUTFormat::RGB565:
        return DecodePixel_RGB565(swap16(pixel));
    case TLUTFormat::RGB5A3:
        return DecodePixel_RGB5A3(swap16(pixel));
    default:
        return 0;
    }
}

static inline void DecodeBytes_C4(u32* dst, const u8* src, const u8* tlut_, TLUTFormat tlutfmt)
{
    const u16* tlut = (u16*)tlut_;
    for (int x = 0; x < 4; x++)
    {
        u8 val = src[x];
        *dst++ = DecodePixel_Paletted(tlut[val >> 4], tlutfmt);
        *dst++ = DecodePixel_Paletted(tlut[val & 0xF], tlutfmt);
    }
}

static inline void DecodeBytes_C8(u32* dst, const u8* src, const u8* tlut_, TLUTFormat tlutfmt)
{
    const u16* tlut = (u16*)tlut_;
    for (int x = 0; x < 8; x++)
    {
        u8 val = src[x];
        *dst++ = DecodePixel_Paletted(tlut[val], tlutfmt);
    }
}

static inline void DecodeBytes_C14X2(u32* dst, const u16* src, const u8* tlut_, TLUTFormat tlutfmt)
{
    const u16* tlut = (u16*)tlut_;
    for (int x = 0; x < 4; x++)
    {
        u16 val = swap16(src[x]);
        *dst++ = DecodePixel_Paletted(tlut[(val & 0x3FFF)], tlutfmt);
    }
}

static inline void DecodeBytes_IA4(u32* dst, const u8* src)
{
    for (int x = 0; x < 8; x++)
    {
        const u8 val = src[x];
        u8 a = Convert4To8(val >> 4);
        u8 l = Convert4To8(val & 0xF);
        dst[x] = (a << 24) | l << 16 | l << 8 | l;
    }
}

static inline void DecodeBytes_RGB5A3(u32* dst, const u16* src)
{
    for (int x = 0; x < 4; x++)
        dst[x] = DecodePixel_RGB5A3(swap16(src[x]));
}

static inline void DecodeBytes_RGBA8(u32* dst, const u16* src, const u16* src2)
{
    for (int x = 0; x < 4; x++)
        dst[x] = ((src[x] & 0xFF) << 24) | ((src[x] & 0xFF00) >> 8) | (src2[x] << 8);
}

static void DecodeDXTBlock(u32* dst, const DXTBlock* src, int pitch)
{
    // S3TC Decoder (Note: GCN decodes differently from PC so we can't use native support)
    // Needs more speed.
    u16 c1 = swap16(src->color1);
    u16 c2 = swap16(src->color2);
    int blue1 = Convert5To8(c1 & 0x1F);
    int blue2 = Convert5To8(c2 & 0x1F);
    int green1 = Convert6To8((c1 >> 5) & 0x3F);
    int green2 = Convert6To8((c2 >> 5) & 0x3F);
    int red1 = Convert5To8((c1 >> 11) & 0x1F);
    int red2 = Convert5To8((c2 >> 11) & 0x1F);
    int colors[4];
    colors[0] = MakeRGBA(red1, green1, blue1, 255);
    colors[1] = MakeRGBA(red2, green2, blue2, 255);
    if (c1 > c2)
    {
        colors[2] = MakeRGBA(DXTBlend(red2, red1), DXTBlend(green2, green1), DXTBlend(blue2, blue1), 255);
        colors[3] = MakeRGBA(DXTBlend(red1, red2), DXTBlend(green1, green2), DXTBlend(blue1, blue2), 255);
    }
    else
    {
        // color[3] is the same as color[2] (average of both colors), but transparent.
        // This differs from DXT1 where color[3] is transparent black.
        colors[2] = MakeRGBA(std::midpoint(red1, red2), std::midpoint(green1, green2), std::midpoint(blue1, blue2), 255);
        colors[3] = MakeRGBA(std::midpoint(red1, red2), std::midpoint(green1, green2), std::midpoint(blue1, blue2), 0);
    }

    for (int y = 0; y < 4; y++)
    {
        int val = src->lines[y];
        for (int x = 0; x < 4; x++)
        {
            dst[x] = colors[(val >> 6) & 3];
            val <<= 2;
        }
        dst += pitch;
    }
}

// `width` and `height` are whole blocks here (GXTex_Decode rounds them up): Dolphin's callers
// give this the texture's size rounded up to the block size
static void _TexDecoder_DecodeImpl(u32* dst, const u8* src, int width, int height, TextureFormat texformat,
                                   const u8* tlut, TLUTFormat tlutfmt)
{
    const int Wsteps4 = (width + 3) / 4;
    const int Wsteps8 = (width + 7) / 8;

    switch (texformat)
    {
    case TextureFormat::C4:
        for (int y = 0; y < height; y += 8)
            for (int x = 0, yStep = (y / 8) * Wsteps8; x < width; x += 8, yStep++)
                for (int iy = 0, xStep = 8 * yStep; iy < 8; iy++, xStep++)
                    DecodeBytes_C4(dst + (y + iy) * width + x, src + 4 * xStep, tlut, tlutfmt);
        break;
    case TextureFormat::I4:
    {
        // Reference C implementation:
        for (int y = 0; y < height; y += 8)
            for (int x = 0; x < width; x += 8)
                for (int iy = 0; iy < 8; iy++, src += 4)
                    for (int ix = 0; ix < 4; ix++)
                    {
                        int val = src[ix];
                        u8 i1 = Convert4To8(val >> 4);
                        u8 i2 = Convert4To8(val & 0xF);
                        memset(dst + (y + iy) * width + x + ix * 2, i1, 4);
                        memset(dst + (y + iy) * width + x + ix * 2 + 1, i2, 4);
                    }
    }
    break;
    case TextureFormat::I8:  // speed critical
    {
        // Reference C implementation
        for (int y = 0; y < height; y += 4)
            for (int x = 0; x < width; x += 8)
                for (int iy = 0; iy < 4; ++iy, src += 8)
                {
                    u32* newdst = dst + (y + iy) * width + x;
                    const u8* newsrc = src;
                    u8 srcval;

                    srcval = (newsrc++)[0];
                    (newdst++)[0] = srcval | (srcval << 8) | (srcval << 16) | (srcval << 24);
                    srcval = (newsrc++)[0];
                    (newdst++)[0] = srcval | (srcval << 8) | (srcval << 16) | (srcval << 24);
                    srcval = (newsrc++)[0];
                    (newdst++)[0] = srcval | (srcval << 8) | (srcval << 16) | (srcval << 24);
                    srcval = (newsrc++)[0];
                    (newdst++)[0] = srcval | (srcval << 8) | (srcval << 16) | (srcval << 24);
                    srcval = (newsrc++)[0];
                    (newdst++)[0] = srcval | (srcval << 8) | (srcval << 16) | (srcval << 24);
                    srcval = (newsrc++)[0];
                    (newdst++)[0] = srcval | (srcval << 8) | (srcval << 16) | (srcval << 24);
                    srcval = (newsrc++)[0];
                    (newdst++)[0] = srcval | (srcval << 8) | (srcval << 16) | (srcval << 24);
                    srcval = newsrc[0];
                    newdst[0] = srcval | (srcval << 8) | (srcval << 16) | (srcval << 24);
                }
    }
    break;
    case TextureFormat::C8:
        for (int y = 0; y < height; y += 4)
            for (int x = 0, yStep = (y / 4) * Wsteps8; x < width; x += 8, yStep++)
                for (int iy = 0, xStep = 4 * yStep; iy < 4; iy++, xStep++)
                    DecodeBytes_C8((u32*)dst + (y + iy) * width + x, src + 8 * xStep, tlut, tlutfmt);
        break;
    case TextureFormat::IA4:
    {
        for (int y = 0; y < height; y += 4)
            for (int x = 0, yStep = (y / 4) * Wsteps8; x < width; x += 8, yStep++)
                for (int iy = 0, xStep = 4 * yStep; iy < 4; iy++, xStep++)
                    DecodeBytes_IA4(dst + (y + iy) * width + x, src + 8 * xStep);
    }
    break;
    case TextureFormat::IA8:
    {
        // Reference C implementation:
        for (int y = 0; y < height; y += 4)
            for (int x = 0; x < width; x += 4)
                for (int iy = 0; iy < 4; iy++, src += 8)
                {
                    u32* ptr = dst + (y + iy) * width + x;
                    u16* s = (u16*)src;
                    ptr[0] = DecodePixel_IA8(s[0]);
                    ptr[1] = DecodePixel_IA8(s[1]);
                    ptr[2] = DecodePixel_IA8(s[2]);
                    ptr[3] = DecodePixel_IA8(s[3]);
                }
    }
    break;
    case TextureFormat::C14X2:
        for (int y = 0; y < height; y += 4)
            for (int x = 0, yStep = (y / 4) * Wsteps4; x < width; x += 4, yStep++)
                for (int iy = 0, xStep = 4 * yStep; iy < 4; iy++, xStep++)
                    DecodeBytes_C14X2(dst + (y + iy) * width + x, (u16*)(src + 8 * xStep), tlut, tlutfmt);
        break;
    case TextureFormat::RGB565:
    {
        // Reference C implementation.
        for (int y = 0; y < height; y += 4)
            for (int x = 0; x < width; x += 4)
                for (int iy = 0; iy < 4; iy++, src += 8)
                {
                    u32* ptr = dst + (y + iy) * width + x;
                    u16* s = (u16*)src;
                    for (int j = 0; j < 4; j++)
                        *ptr++ = DecodePixel_RGB565(swap16(*s++));
                }
    }
    break;
    case TextureFormat::RGB5A3:
    {
        // Reference C implementation:
        for (int y = 0; y < height; y += 4)
            for (int x = 0; x < width; x += 4)
                for (int iy = 0; iy < 4; iy++, src += 8)
                    DecodeBytes_RGB5A3(dst + (y + iy) * width + x, (u16*)src);
    }
    break;
    case TextureFormat::RGBA8:  // speed critical
    {
        // Reference C implementation.
        for (int y = 0; y < height; y += 4)
            for (int x = 0; x < width; x += 4)
            {
                for (int iy = 0; iy < 4; iy++)
                    DecodeBytes_RGBA8(dst + (y + iy) * width + x, (u16*)src + 4 * iy, (u16*)src + 4 * iy + 16);
                src += 64;
            }
    }
    break;
    case TextureFormat::CMPR:  // speed critical
        // The metroid games use this format almost exclusively.
        {
            for (int y = 0; y < height; y += 8)
            {
                for (int x = 0; x < width; x += 8)
                {
                    DecodeDXTBlock((u32*)dst + y * width + x, (DXTBlock*)src, width);
                    src += sizeof(DXTBlock);
                    DecodeDXTBlock((u32*)dst + y * width + x + 4, (DXTBlock*)src, width);
                    src += sizeof(DXTBlock);
                    DecodeDXTBlock((u32*)dst + (y + 4) * width + x, (DXTBlock*)src, width);
                    src += sizeof(DXTBlock);
                    DecodeDXTBlock((u32*)dst + (y + 4) * width + x + 4, (DXTBlock*)src, width);
                    src += sizeof(DXTBlock);
                }
            }
            break;
        }
    }
}

// ---- The interface of texture_decode.h (glue written for RecompArch) -------------------------

uint32_t GXTex_BlockW(uint32_t fmt)
{
    return (uint32_t)TexDecoder_GetBlockWidthInTexels((TextureFormat)fmt);
}

uint32_t GXTex_BlockH(uint32_t fmt)
{
    return (uint32_t)TexDecoder_GetBlockHeightInTexels((TextureFormat)fmt);
}

// (the size of the whole blocks, as the hardware stores them: Dolphin's callers round the size up
// to the block size before TexDecoder_GetTextureSizeInBytes)
uint32_t GXTex_Size(uint32_t fmt, uint32_t w, uint32_t h)
{
    const u32 bw = GXTex_BlockW(fmt), bh = GXTex_BlockH(fmt);
    const u32 aw = (w + bw - 1) / bw * bw, ah = (h + bh - 1) / bh * bh;
    return (uint32_t)TexDecoder_GetTextureSizeInBytes((int)aw, (int)ah, (TextureFormat)fmt);
}

void GXTex_Decode(uint32_t* dst, const uint8_t* src, uint32_t w, uint32_t h, uint32_t fmt, const uint8_t* tlut,
                  uint32_t tlutFmt)
{
    if (!w || !h) return;
    if (!IsValidTextureFormat(fmt))
    {
        // (Dolphin writes nothing; the previous build showed opaque magenta, bytes FF 00 FF FF)
        for (size_t i = 0; i < (size_t)w * h; i++) dst[i] = 0xFFFF00FFu;
        return;
    }
    const TextureFormat texformat = (TextureFormat)fmt;
    // The palette of a palette format: as it lies in RAM, big-endian (the decoder swaps the
    // entries it needs, as Dolphin's). A texture that names a palette it doesn't have is
    // transparent black. The decoder reads it as 16-bit values: an odd address is copied first.
    std::vector<u8> tlutCopy;
    if (IsColorIndexed(texformat))
    {
        if (!tlut)
        {
            memset(dst, 0, (size_t)w * h * 4);
            return;
        }
        if ((uintptr_t)tlut & 1)
        {
            const size_t n = texformat == TextureFormat::C4 ? 32 : texformat == TextureFormat::C8 ? 512 : 32768;
            tlutCopy.assign(tlut, tlut + n);
            tlut = tlutCopy.data();
        }
    }
    // The same for the texture data
    const u32 bw = GXTex_BlockW(fmt), bh = GXTex_BlockH(fmt);
    const u32 aw = (w + bw - 1) / bw * bw, ah = (h + bh - 1) / bh * bh;
    std::vector<u8> srcCopy;
    if ((uintptr_t)src & 1)
    {
        srcCopy.assign(src, src + GXTex_Size(fmt, w, h));
        src = srcCopy.data();
    }
    // Dolphin's decoder writes whole blocks (its callers give it a buffer of the rounded-up
    // size): a size that isn't a whole number of blocks is decoded as the rounded-up one and
    // cropped
    if (aw == w && ah == h)
    {
        _TexDecoder_DecodeImpl(dst, src, (int)w, (int)h, texformat, tlut, (TLUTFormat)tlutFmt);
        return;
    }
    std::vector<u32> full((size_t)aw * ah);
    _TexDecoder_DecodeImpl(full.data(), src, (int)aw, (int)ah, texformat, tlut, (TLUTFormat)tlutFmt);
    for (u32 y = 0; y < h; y++)
        memcpy(dst + (size_t)y * w, full.data() + (size_t)y * aw, (size_t)w * 4);
}

// ---- EFB copies: the tile encoders of VideoCommon/TextureConversionShader.cpp ----------------

uint32_t GXTex_CopyTexFormat(uint32_t copyFmt)
{
    if (copyFmt > (u32)EFBCopyFormat::GB8) return ~0u;
    return (uint32_t)TexDecoder_GetEFBCopyBaseFormat((EFBCopyFormat)copyFmt);
}

// Dolphin's shaders write one 4-byte pixel per few texels and the pixel's bytes go to RAM in the
// order of its .b, .g, .r, .a (the shader's output is a BGRA-ordered row of RAM); this does the
// same texel by texel: each encoder below fills the bytes of one texel (or one pair of them)
// in the order they lie in RAM. The values are the EFB's 8-bit ones: the shader's
// WriteToBitDepth(n) (floor(v * 255 / 2^(8-n))) is v >> (8 - n).
namespace
{
struct Rgba
{
    u8 r, g, b, a;
};

// The component of a copy texel an encoder takes
enum class Comp { R, G, B, A };

u8 Pick(const Rgba& c, Comp k)
{
    return k == Comp::R ? c.r : k == Comp::G ? c.g : k == Comp::B ? c.b : c.a;
}
}  // namespace

void GXTex_EncodeCopy(uint8_t* dst, uint32_t dstSize, uint32_t stride, const uint8_t* rgba, uint32_t pitch, uint32_t w,
                      uint32_t h, uint32_t copyFmt)
{
    const u32 texFmt = GXTex_CopyTexFormat(copyFmt);
    if (texFmt == ~0u || !w || !h) return;
    const EFBCopyFormat fmt = (EFBCopyFormat)copyFmt;
    // The copy's blocks (the texture format's: TexDecoder_GetEFBCopyBlockWidthInTexels /
    // HeightInTexels give the same sizes)
    const u32 bw = GXTex_BlockW(texFmt), bh = GXTex_BlockH(texFmt);
    const u32 blockBytes = GXTex_Size(texFmt, bw, bh);
    // A texel the copy doesn't reach (a block that sticks out of a copy that isn't a whole number
    // of blocks wide or high; Dolphin's shader reads the real EFB there, which we don't have) is
    // zero, and so are its bytes
    auto texel = [&](u32 x, u32 y) {
        if (x >= w || y >= h) return Rgba{ 0, 0, 0, 0 };
        const u8* p = rgba + (size_t)y * pitch + (size_t)x * 4;
        return Rgba{ p[0], p[1], p[2], p[3] };
    };
    const u32 blocksX = (w + bw - 1) / bw, blocksY = (h + bh - 1) / bh;
    u8 block[64];
    for (u32 by = 0; by < blocksY; by++)
        for (u32 bx = 0; bx < blocksX; bx++)
        {
            const u32 x0 = bx * bw, y0 = by * bh;
            u8* o = block;
            switch (fmt)
            {
            case EFBCopyFormat::R4:  // WriteC4Encoder("r"): two texels to a byte, the first in the high nibble
                for (u32 y = 0; y < bh; y++)
                    for (u32 x = 0; x < bw; x += 2)
                        *o++ = (u8)(((texel(x0 + x, y0 + y).r >> 4) << 4) | (texel(x0 + x + 1, y0 + y).r >> 4));
                break;
            case EFBCopyFormat::R8_0x1:  // WriteC8Encoder: one component a texel
            case EFBCopyFormat::R8:
            case EFBCopyFormat::A8:
            case EFBCopyFormat::G8:
            case EFBCopyFormat::B8:
            {
                const Comp k = Comp::R;   // (the copy shader already put A8's, G8's and B8's channel in R)
                for (u32 y = 0; y < bh; y++)
                    for (u32 x = 0; x < bw; x++)
                        *o++ = Pick(texel(x0 + x, y0 + y), k);
                break;
            }
            case EFBCopyFormat::RA4:  // WriteCC4Encoder("ar"): alpha in the high nibble, R in the low
                for (u32 y = 0; y < bh; y++)
                    for (u32 x = 0; x < bw; x++)
                    {
                        const Rgba c = texel(x0 + x, y0 + y);
                        *o++ = (u8)(((c.a >> 4) << 4) | (c.r >> 4));
                    }
                break;
            case EFBCopyFormat::RA8:  // WriteCC8Encoder("ar"): alpha, then R
            case EFBCopyFormat::RG8:  // ("gr": G, then R)
            case EFBCopyFormat::GB8:  // ("bg": B, then G)
            {
                // (RG8 and GB8 too: the copy shader put their two channels in A and R)
                const Comp first = Comp::A;
                const Comp second = Comp::R;
                for (u32 y = 0; y < bh; y++)
                    for (u32 x = 0; x < bw; x++)
                    {
                        const Rgba c = texel(x0 + x, y0 + y);
                        *o++ = Pick(c, first);
                        *o++ = Pick(c, second);
                    }
                break;
            }
            case EFBCopyFormat::RGB565:  // WriteRGB565Encoder: rrrrrggg gggbbbbb, big-endian
                for (u32 y = 0; y < bh; y++)
                    for (u32 x = 0; x < bw; x++)
                    {
                        const Rgba c = texel(x0 + x, y0 + y);
                        const u32 r = c.r >> 3, g = c.g >> 2, b = c.b >> 3;
                        *o++ = (u8)(r * 8 + g / 8);
                        *o++ = (u8)(b + (g % 8) * 32);
                    }
                break;
            case EFBCopyFormat::RGB5A3:  // WriteRGB5A3Encoder
                for (u32 y = 0; y < bh; y++)
                    for (u32 x = 0; x < bw; x++)
                    {
                        const Rgba c = texel(x0 + x, y0 + y);
                        if (c.a >= 224)  // (the shader's alpha > 0.878, 224/255 = 0.8784: opaque, 1rrrrrgg gggbbbbb)
                        {
                            const u32 r = c.r >> 3, g = c.g >> 3, b = c.b >> 3;
                            *o++ = (u8)(r * 4 + g / 8 + 128);
                            *o++ = (u8)(b + (g % 8) * 32);
                        }
                        else  // (0aaarrrr ggggbbbb)
                        {
                            *o++ = (u8)((c.r >> 4) + (c.a >> 5) * 16);
                            *o++ = (u8)((c.b >> 4) + (c.g >> 4) * 16);
                        }
                    }
                break;
            case EFBCopyFormat::RGBA8:  // WriteRGBA8Encoder: the tile's AR texels, then its GB texels
                for (u32 y = 0; y < bh; y++)
                    for (u32 x = 0; x < bw; x++)
                    {
                        const Rgba c = texel(x0 + x, y0 + y);
                        o[0] = c.a;
                        o[1] = c.r;
                        o[32] = c.g;
                        o[33] = c.b;
                        o += 2;
                    }
                break;
            }
            // the block to RAM: its row of blocks `stride` bytes below the last, cut at the end
            const uint64_t at = (uint64_t)by * stride + (uint64_t)bx * blockBytes;
            if (at + blockBytes > dstSize) continue;   // (a block that doesn't fit whole isn't written)
            memcpy(dst + at, block, blockBytes);
        }
}
