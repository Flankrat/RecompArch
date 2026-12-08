// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <string>

struct GfxTexture;

// Dolphin-compatible custom texture packs: files named
//   tex1_<w>x<h>[_m]_<xxh64 of data>[_<xxh64 of used palette>|_$]_<fmt>.png/.dds
// anywhere under <pack dir>/<game ID> (the layout of Dolphin's Load/Textures), e.g. RENE8P.
void HiRes_Init(const std::string& configuredDir);
bool HiRes_Enabled();
// Drops the pack (its file list and the textures loaded from it): the renderer's thread, when
// the player turns packs off or picks another folder while playing (then HiRes_Init again)
void HiRes_Shutdown();

// Looks up a replacement for a texture about to be decoded. `data` covers the base
// level, `tlut` the 512-byte-aligned TMEM palette (CI formats). Returns a texture with
// a reference owned by the caller, or nullptr.
GfxTexture* HiRes_Find(const uint8_t* data, uint32_t dataSize, const uint8_t* tlut, uint32_t tlutSize, uint32_t fmt, uint32_t w,
                       uint32_t h, bool mipmapped);

// A texture's exact name as Dolphin names it (its dumps and packs; graphics mods' targets,
// graphics_mods.h): tex1_<w>x<h>[_m]_<data hash>[_<palette hash>]_<fmt>; "" for a palette
// texture whose palette isn't all in TMEM
std::string HiRes_TextureName(const uint8_t* data, uint32_t dataSize, const uint8_t* tlut, uint32_t tlutSize, uint32_t fmt,
                              uint32_t w, uint32_t h, bool mipmapped);

// A texture made of a whole .png or .dds file's bytes (its own mip levels, none made), with a
// reference owned by the caller; nullptr if it can't be read. Graphics mods' material
// textures (graphics_mods.h), as Dolphin's texture assets (Assets/CustomTextureData.cpp).
// The renderer's thread.
GfxTexture* HiRes_TextureFromBytes(const std::string& bytes);
// A cube map (cube: six faces) or 2D texture array (its layers, maybe one) from a .dds file's
// bytes, for graphics mods' material textures of those types (Dolphin's texture assets of type
// "texturecube" / "texture2darray", which it reads only from .dds files). nullptr: why says why.
GfxTexture* HiRes_LayeredFromBytes(const std::string& bytes, bool cube, std::string& why);

// --dump-textures: writes every decoded texture as <exe>/dump/textures/<game ID>/<name>.png
extern bool g_dumpTextures;
void HiRes_Dump(const uint8_t* data, uint32_t dataSize, const uint8_t* tlut, uint32_t tlutSize, uint32_t fmt, uint32_t w, uint32_t h,
                bool mipmapped, const uint32_t* rgba);
