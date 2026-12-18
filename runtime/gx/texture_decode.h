// SPDX-License-Identifier: GPL-2.0-or-later
// GX texture formats: their sizes, decoding to RGBA, and the encoding of EFB copies
// (texture_decode.cpp).
#pragma once

#include <cstdint>

// The texture formats (the values of the GX registers, as Dolphin's TextureFormat)
enum : uint32_t
{
    TF_I4 = 0x0,
    TF_I8 = 0x1,
    TF_IA4 = 0x2,
    TF_IA8 = 0x3,
    TF_RGB565 = 0x4,
    TF_RGB5A3 = 0x5,
    TF_RGBA8 = 0x6,
    TF_C4 = 0x8,
    TF_C8 = 0x9,
    TF_C14X2 = 0xA,
    TF_CMPR = 0xE,
};

// A format's block size in texels (Dolphin's TexDecoder_GetBlockWidthInTexels / HeightInTexels)
uint32_t GXTex_BlockW(uint32_t fmt);
uint32_t GXTex_BlockH(uint32_t fmt);
// The bytes a w x h texture of a format takes in RAM: whole blocks (w and h round up to the
// block size), as the hardware lays it out (Dolphin's TexDecoder_GetTextureSizeInBytes on the
// rounded-up size)
uint32_t GXTex_Size(uint32_t fmt, uint32_t w, uint32_t h);
// Decodes a texture to w x h pixels of 4 bytes in memory: R, G, B, A (so 0xAABBGGRR as a
// little-endian uint32_t). `src` is the texture as it lies in RAM (GXTex_Size bytes, big-endian,
// in blocks); `tlut` the palette as it lies in RAM (big-endian 16-bit entries, 16 for C4, 256 for
// C8, 16384 for C14X2; may be null for the formats without a palette) in the TLUT format
// `tlutFmt` (0 IA8, 1 RGB565, 2 RGB5A3). Every pixel of a format that doesn't exist is opaque
// magenta (bytes FF 00 FF FF); a palette format given no palette (`tlut` null) is transparent
// black (all bytes 0).
void GXTex_Decode(uint32_t* dst, const uint8_t* src, uint32_t w, uint32_t h, uint32_t fmt, const uint8_t* tlut,
                  uint32_t tlutFmt);

// The texture format an EFB copy format (0-12, BP 0x52's) writes into RAM: I4, I8, IA4, IA8,
// RGB565, RGB5A3 or RGBA8; ~0u for the formats that don't exist
uint32_t GXTex_CopyTexFormat(uint32_t copyFmt);
// Encodes an EFB copy into RAM the way the console's copy does: the texture format
// GXTex_CopyTexFormat gives, in its blocks, `stride` bytes from one row of blocks to the next
// (BP 0x4D x 32: a copy can fill part of a bigger texture). `rgba`: the w x h copy (R in byte
// 0, `pitch` bytes per row) as the copy shader made it: an intensity format's value in R, its
// alpha in A. Writes nothing past dst + dstSize.
void GXTex_EncodeCopy(uint8_t* dst, uint32_t dstSize, uint32_t stride, const uint8_t* rgba, uint32_t pitch, uint32_t w,
                      uint32_t h, uint32_t copyFmt);
