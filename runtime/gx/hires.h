// Copyright 2009 Dolphin Emulator Project
// Copyright 2021 Dolphin Emulator Project
// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Modified for RecompArch: the interface of hires.cpp, which ports Dolphin's custom textures
// (VideoCommon/HiresTextures.cpp, TextureInfo.cpp CalculateTextureName,
// Assets/CustomTextureData.cpp). Dolphin's HiresTexture class and TextureInfo are replaced by
// the free functions below; see hires.cpp for the list of changes.
#pragma once
#include <cstdint>
#include <string>

struct GfxTexture;

// Texture dumps (--dump-textures, or the setting): false at start
extern bool g_dumpTextures;

// The inputs every name-based call takes, in this order:
//   data, dataSize   the texture's base level as it lies in guest RAM, GXTex_Size bytes
//   pal, palSize     TMEM from the texture's palette address to TMEM's end (C4/C8/C14X2 only)
//   fmt              the GX texture format (TF_*, texture_decode.h)
//   w, h             its size
//   mipmapped        whether the texture has mipmaps

// Builds the list of pack files for the running game. folder: the only place to look ("" =
// the usual places). May run again after HiRes_Shutdown.
void HiRes_Init(const std::string& folder);
// Whether the list has at least one file
bool HiRes_Enabled();
// Forgets the list and every texture loaded from it
void HiRes_Shutdown();

// The pack's replacement for this texture, or null. The caller owns one reference.
GfxTexture* HiRes_Find(const uint8_t* data, uint32_t dataSize, const uint8_t* pal, uint32_t palSize, uint32_t fmt,
                       uint32_t w, uint32_t h, bool mipmapped);
// The texture's Dolphin name (tex1_...), without extension; "" when it has none
std::string HiRes_TextureName(const uint8_t* data, uint32_t dataSize, const uint8_t* pal, uint32_t palSize,
                              uint32_t fmt, uint32_t w, uint32_t h, bool mipmapped);
// Writes the decoded base level (w x h RGBA words) as <name>.png into the dump folder, once
// per name
void HiRes_Dump(const uint8_t* data, uint32_t dataSize, const uint8_t* pal, uint32_t palSize, uint32_t fmt,
                uint32_t w, uint32_t h, bool mipmapped, const uint32_t* rgba);

// A texture from a file's bytes (graphics mods' material textures): a .dds (its first layer,
// its own levels) or any image the image library reads (one level). Null when unreadable. The
// caller owns one reference.
GfxTexture* HiRes_TextureFromBytes(const std::string& bytes);
// A cube map (cube) or 2D array of every layer of a .dds file's bytes. Null with why set (a
// sentence for the player) when it can't be made. The caller owns one reference.
GfxTexture* HiRes_LayeredFromBytes(const std::string& bytes, bool cube, std::string& why);
