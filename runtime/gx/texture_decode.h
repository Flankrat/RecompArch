// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>

enum GXTexFmt : uint32_t
{
    TF_I4 = 0, TF_I8 = 1, TF_IA4 = 2, TF_IA8 = 3, TF_RGB565 = 4, TF_RGB5A3 = 5, TF_RGBA8 = 6,
    TF_C4 = 8, TF_C8 = 9, TF_C14X2 = 10, TF_CMPR = 14,
};

// Encoded byte size of a w*h texture (rounded to whole blocks)
uint32_t GXTex_Size(uint32_t fmt, uint32_t w, uint32_t h);
uint32_t GXTex_BlockW(uint32_t fmt);
uint32_t GXTex_BlockH(uint32_t fmt);
// Decode to RGBA8 (R in byte 0). `tlut` points at big-endian palette entries for CI formats.
void GXTex_Decode(uint32_t* dst, const uint8_t* src, uint32_t w, uint32_t h, uint32_t fmt, const uint8_t* tlut, uint32_t tlutFmt);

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
