// Copyright 2009 Dolphin Emulator Project
// Copyright 2021 Dolphin Emulator Project
// Copyright 2023 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// HD texture packs (Dolphin's custom textures), texture names and texture dumps.
//
// Modified for RecompArch from Dolphin (commit 44f6a70):
// - Source/Core/VideoCommon/TextureInfo.cpp: TextureInfo::CalculateTextureName and
//   NameDetails::GetFullName (CalculateTextureName below). Takes the texture's bytes and the
//   palette area directly instead of a TextureInfo; a palette range past the end of that area
//   gives no name (Dolphin instead refuses a palette area smaller than the whole palette).
//   XXH64 is written here (Dolphin uses the xxHash library).
// - Source/Core/VideoCommon/HiresTextures.cpp: HiresTexture::Update, Clear, Search,
//   GetNameArbPair, GetTextureDirectoriesWithGameId (HiRes_Init, HiRes_Shutdown, HiRes_Find
//   below). Several roots, every game-ID folder of each root (by ID kind, then by root) and
//   other releases' full IDs as a fallback; no "<game ID>.txt" marker folders; names compared
//   in lower case; .dds wins over a .png of the same file name; _mip files aren't entries;
//   textures loaded on first use and kept (no asset library, no reload on change, no
//   preloading); the _arb marker is only taken out of the name.
// - Source/Core/VideoCommon/Assets/CustomTextureData.cpp: ParseDDSHeader, LoadDDSTexture,
//   ReadMipLevel, the DDS structures from Microsoft's DDS.h (ParseDDSHeader, ImportDdsTextureBlob below).
//   Reads from memory; BC1/2/3/7 and 32-bit RGBA (also from a DX10 header), sRGB read as
//   plain; no 24-bit RGB; rows always packed (the header's pitch isn't used); DX10 cube maps
//   and arrays read as layers; size, level and layer limits; a truncated plain texture keeps
//   its whole levels, a layered one must be whole.
// - Texture dumps follow VideoCommon/TextureUtils.cpp TextureDumper::DumpTexture (base level
//   only, no file overwritten).

#include "hires.h"

#include "gfx.h"
#include "texture_decode.h"
#include "../game_folder.h"
#include "../log.h"
#include "../region.h"
#include "../platform/image.h"
#include "../platform/platform.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

bool g_dumpTextures = false;

namespace
{
// ---------------------------------------------------------------- XXH64 (seed 0)
// The public xxHash64 algorithm, little-endian reads.
constexpr uint64_t kPrime1 = 0x9E3779B185EBCA87ull;
constexpr uint64_t kPrime2 = 0xC2B2AE3D27D4EB4Full;
constexpr uint64_t kPrime3 = 0x165667B19E3779F9ull;
constexpr uint64_t kPrime4 = 0x85EBCA77C2B2AE63ull;
constexpr uint64_t kPrime5 = 0x27D4EB2F165667C5ull;

inline uint64_t Rotl64(uint64_t x, int r)
{
    return (x << r) | (x >> (64 - r));
}
inline uint64_t Read64(const uint8_t* p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}
inline uint32_t Read32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline uint64_t XxRound(uint64_t acc, uint64_t input)
{
    acc += input * kPrime2;
    acc = Rotl64(acc, 31);
    return acc * kPrime1;
}
inline uint64_t XxMerge(uint64_t acc, uint64_t v)
{
    acc ^= XxRound(0, v);
    return acc * kPrime1 + kPrime4;
}

uint64_t XXH64(const void* data, size_t len)
{
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t left = len;   // (counted, so no pointer arithmetic past the end or on null)
    uint64_t h;
    if (left >= 32)
    {
        uint64_t v1 = kPrime1 + kPrime2, v2 = kPrime2, v3 = 0, v4 = 0 - kPrime1;
        do
        {
            v1 = XxRound(v1, Read64(p));
            v2 = XxRound(v2, Read64(p + 8));
            v3 = XxRound(v3, Read64(p + 16));
            v4 = XxRound(v4, Read64(p + 24));
            p += 32;
            left -= 32;
        } while (left >= 32);
        h = Rotl64(v1, 1) + Rotl64(v2, 7) + Rotl64(v3, 12) + Rotl64(v4, 18);
        h = XxMerge(h, v1);
        h = XxMerge(h, v2);
        h = XxMerge(h, v3);
        h = XxMerge(h, v4);
    }
    else
    {
        h = kPrime5;
    }
    h += (uint64_t)len;
    for (; left >= 8; p += 8, left -= 8)
    {
        h ^= XxRound(0, Read64(p));
        h = Rotl64(h, 27) * kPrime1 + kPrime4;
    }
    if (left >= 4)
    {
        h ^= (uint64_t)Read32(p) * kPrime1;
        h = Rotl64(h, 23) * kPrime2 + kPrime3;
        p += 4;
        left -= 4;
    }
    for (; left > 0; p++, left--)
    {
        h ^= (uint64_t)*p * kPrime5;
        h = Rotl64(h, 11) * kPrime1;
    }
    h ^= h >> 33;
    h *= kPrime2;
    h ^= h >> 29;
    h *= kPrime3;
    h ^= h >> 32;
    return h;
}

// ---------------------------------------------------------------- names (TextureInfo.cpp)
constexpr std::string_view s_format_prefix{ "tex1_" };

// Dolphin's TextureInfo::NameDetails
struct NameDetails
{
    std::string base_name;     // tex1_<w>x<h>[_m]
    std::string texture_name;  // the data hash
    std::string tlut_name;     // _<palette hash>, or ""
    std::string format_name;   // the format number
    bool Valid() const { return !base_name.empty(); }
    std::string GetFullName() const { return std::format("{}_{}{}_{}", base_name, texture_name, tlut_name, format_name); }
};

// TexDecoder_GetPaletteSize: the bytes a palette format's whole palette takes (0: no palette)
uint32_t PaletteSize(uint32_t fmt)
{
    switch (fmt)
    {
    case TF_C4: return 16 * 2;
    case TF_C8: return 256 * 2;
    case TF_C14X2: return 16384 * 2;
    default: return 0;
    }
}

// TextureInfo::CalculateTextureName. No name (Valid() false) without data, or when the used
// palette entries don't all lie inside the palette area.
NameDetails CalculateTextureName(const uint8_t* data, uint32_t texture_size, const uint8_t* tlut_data,
                                 uint32_t tlut_area, uint32_t fmt, uint32_t width, uint32_t height, bool mipmapped)
{
    if (!data || texture_size == 0) return {};

    const uint8_t* tlut = tlut_data;
    size_t tlut_size = PaletteSize(fmt);

    // the lowest and highest palette index used
    uint32_t min = 0xffff;
    uint32_t max = 0;
    switch (tlut_size)
    {
    case 0:
        break;
    case 16 * 2:
        for (size_t i = 0; i < texture_size; i++)
        {
            const uint32_t low_nibble = data[i] & 0xf;
            const uint32_t high_nibble = data[i] >> 4;
            min = std::min({ min, low_nibble, high_nibble });
            max = std::max({ max, low_nibble, high_nibble });
        }
        break;
    case 256 * 2:
        for (size_t i = 0; i < texture_size; i++)
        {
            const uint32_t texture_byte = data[i];
            min = std::min(min, texture_byte);
            max = std::max(max, texture_byte);
        }
        break;
    case 16384 * 2:
        // (as Dolphin: one byte byte-swapped as a halfword, so the index is (byte & 0x3f) << 8)
        for (size_t i = 0; i < texture_size; i += sizeof(uint16_t))
        {
            const uint16_t halfword = data[i];
            const uint32_t texture_halfword = (uint16_t)((halfword << 8) | (halfword >> 8)) & 0x3fff;
            min = std::min(min, texture_halfword);
            max = std::max(max, texture_halfword);
        }
        break;
    }
    if (tlut_size > 0)
    {
        tlut_size = 2 * (size_t)(max + 1 - min);
        // the used entries must lie inside the palette area
        if (!tlut_data || 2 * (size_t)min + tlut_size > tlut_area) return {};
        tlut += 2 * min;
    }

    const uint64_t tex_hash = XXH64(data, texture_size);
    const uint64_t tlut_hash = tlut_size ? XXH64(tlut, tlut_size) : 0;

    NameDetails d;
    d.base_name = std::format("{}{}x{}{}", s_format_prefix, width, height, mipmapped ? "_m" : "");
    d.texture_name = std::format("{:016x}", tex_hash);
    d.tlut_name = tlut_size ? std::format("_{:016x}", tlut_hash) : "";
    d.format_name = std::to_string(fmt);
    return d;
}
}  // namespace

std::string HiRes_TextureName(const uint8_t* data, uint32_t dataSize, const uint8_t* pal, uint32_t palSize,
                              uint32_t fmt, uint32_t w, uint32_t h, bool mipmapped)
{
    NameDetails d = CalculateTextureName(data, dataSize, pal, palSize, fmt, w, h, mipmapped);
    return d.Valid() ? d.GetFullName() : std::string();
}

// ---------------------------------------------------------------- the pack's files (HiresTextures.cpp)
namespace
{
// One replacement file (Dolphin's s_hires_texture_id_to_arbmipmap entry and its cached
// HiresTexture in one)
struct HiresEntry
{
    fs::path path;
    std::string file_name;            // lower-case name without extension, _arb still in it
    bool dds = false;
    bool arbitrary_mipmaps = false;   // (the name had _arb; nothing else uses it)
    bool tried = false;               // loaded once already (tex null: that failed)
    GfxTexture* tex = nullptr;        // the cache's own reference
};

// lower-case name without extension and _arb -> its file
std::unordered_map<std::string, HiresEntry> s_hires_textures;

std::string ToLower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

// A path as UTF-8 (path::string() can throw on Windows for names outside the code page)
std::string Utf8(const fs::path& p)
{
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

// GetNameArbPair: the exact name first, then the two wildcards
HiresEntry* GetNameArbPair(const NameDetails& texture_name_details)
{
    if (s_hires_textures.empty() || !texture_name_details.Valid()) return nullptr;

    // look for an exact match first
    const std::string full_name = texture_name_details.GetFullName();
    if (auto iter = s_hires_textures.find(full_name); iter != s_hires_textures.end()) return &iter->second;

    // single wildcard ignoring the palette hash
    const std::string texture_name_single_wildcard_tlut = std::format(
        "{}_{}_$_{}", texture_name_details.base_name, texture_name_details.texture_name, texture_name_details.format_name);
    if (auto iter = s_hires_textures.find(texture_name_single_wildcard_tlut); iter != s_hires_textures.end())
        return &iter->second;

    // single wildcard ignoring the texture hash
    const std::string texture_name_single_wildcard_tex = std::format(
        "{}_${}_{}", texture_name_details.base_name, texture_name_details.tlut_name, texture_name_details.format_name);
    if (auto iter = s_hires_textures.find(texture_name_single_wildcard_tex); iter != s_hires_textures.end())
        return &iter->second;

    return nullptr;
}

// GetTextureDirectoriesWithGameId, changed: several roots and every game-ID folder of them. By ID
// kind first, then by root: the full ID's folder in every root, then the first four characters'
// folder in every root, then the first three characters'. full_id_only: the full ID's folders only.
std::vector<fs::path> GetTextureDirectoriesWithGameId(const std::vector<fs::path>& roots, const std::string& game_id,
                                                      bool full_id_only)
{
    std::vector<fs::path> result;
    for (size_t len : { game_id.size(), (size_t)4, (size_t)3 })
    {
        if (len > game_id.size()) continue;
        if (full_id_only && len != game_id.size()) continue;
        const std::string name = game_id.substr(0, len);
        for (const fs::path& root_directory : roots)
        {
            const fs::path dir = root_directory / name;
            std::error_code ec;
            if (!fs::is_directory(dir, ec)) continue;
            // (an ID shorter than 5 characters names the same folder twice)
            if (std::find(result.begin(), result.end(), dir) == result.end()) result.push_back(dir);
        }
    }
    return result;
}

// Common::DoFileSearch (recursive, sorted) for the files that can be entries, then the entry
// rules of HiresTexture::Update. Returns how many entries it added.
size_t ScanTextureDirectory(const fs::path& texture_directory)
{
    std::vector<fs::path> texture_paths;
    std::error_code error;
    auto it = fs::recursive_directory_iterator(texture_directory, fs::directory_options::skip_permission_denied, error);
    for (; !error && it != fs::recursive_directory_iterator(); it.increment(error))
    {
        std::error_code ec;
        if (!it->is_regular_file(ec)) continue;
        const std::string ext = ToLower(Utf8(it->path().extension()));
        if (ext == ".png" || ext == ".dds") texture_paths.push_back(it->path());
    }
    if (error) LOG_WARN("texture pack: stopped reading {}: {}", Utf8(texture_directory), error.message());
    // sorted as whole UTF-8 path strings with the platform's separator, like DoFileSearch, not
    // folder by folder: "hud-hd/x" comes before "hud/x", and "hud2\x" before "hud\x" on Windows
    std::vector<std::pair<std::string, fs::path>> keyed;
    keyed.reserve(texture_paths.size());
    for (fs::path& path : texture_paths)
    {
        path.make_preferred();
        keyed.emplace_back(Utf8(path), std::move(path));
    }
    std::sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < keyed.size(); i++) texture_paths[i] = std::move(keyed[i].second);

    size_t added = 0;
    bool failed_insert = false;
    for (const fs::path& path : texture_paths)
    {
        std::string filename = ToLower(Utf8(path.stem()));
        if (filename.substr(0, s_format_prefix.length()) != s_format_prefix) continue;
        // a mip level of another file, not a texture of its own
        if (filename.find("_mip") != std::string::npos) continue;

        const std::string file_name = filename;   // (before _arb is taken out)
        const size_t arb_index = filename.rfind("_arb");
        const bool has_arbitrary_mipmaps = arb_index != std::string::npos;
        if (has_arbitrary_mipmaps) filename.erase(arb_index, 4);

        const bool dds = ToLower(Utf8(path.extension())) == ".dds";
        const auto [iter, inserted] = s_hires_textures.try_emplace(filename);
        if (inserted)
        {
            added++;
        }
        else if (dds && !iter->second.dds && iter->second.file_name == file_name)
        {
            // the .dds wins over a .png of exactly the same file name; a .png and an _arb .dds
            // (or the other way round) only share the name after _arb is taken out, and there
            // the first file found stays
        }
        else
        {
            failed_insert = true;
            continue;
        }
        iter->second.path = path;
        iter->second.file_name = file_name;
        iter->second.dds = dds;
        iter->second.arbitrary_mipmaps = has_arbitrary_mipmaps;
    }
    if (failed_insert) LOG_DEBUG("texture pack: some names in {} were found before; the first one is used", Utf8(texture_directory));
    return added;
}

// Where packs are: the folder given, or the usual places in order
std::vector<fs::path> TextureRoots(const std::string& folder)
{
    std::vector<fs::path> roots;
    if (!folder.empty())
    {
        roots.push_back(fs::path(folder));
        return roots;
    }
    if (GameFolder_PerGame()) roots.push_back(GameFolder_Current() / "textures");
    const fs::path user = Platform_UserDir();
    roots.push_back(user / "textures");
    roots.push_back(user / "game" / "textures");
    roots.push_back(user / ".." / "game" / "textures");
    const fs::path dolphin = Platform_DolphinTextureDir();
    if (!dolphin.empty()) roots.push_back(dolphin);
    return roots;
}

// Scans the roots' folders for one game ID (in GetTextureDirectoriesWithGameId's order); the
// entries added
size_t ScanGameId(const std::vector<fs::path>& roots, const std::string& game_id, bool full_id_only)
{
    size_t added = 0;
    for (const fs::path& dir : GetTextureDirectoriesWithGameId(roots, game_id, full_id_only))
        added += ScanTextureDirectory(dir);
    return added;
}

void Clear()
{
    for (auto& [name, entry] : s_hires_textures) Gfx_Release(entry.tex);
    s_hires_textures.clear();
}
}  // namespace

// HiresTexture::Update
void HiRes_Init(const std::string& folder)
{
    Clear();
    // a FIFO recording plays without a game: no pack
    if (!Region_Selected()) return;
    const std::string game_id = Region_Current().gameId ? Region_Current().gameId : "";
    if (game_id.empty()) return;

    const std::vector<fs::path> roots = TextureRoots(folder);
    std::string used_id = game_id;
    if (ScanGameId(roots, game_id, false) == 0)
    {
        // a pack made for another release of the same game: that release's full ID only (its
        // 4- and 3-character folders could be another game's)
        const GameInfo* game = Region_Current().gameInfo;
        for (size_t i = 0; game && i < kReleaseCount; i++)
        {
            const GameRelease* r = kReleases[i];
            if (!r || r->gameInfo != game || !r->gameId || game_id == r->gameId) continue;
            if (ScanGameId(roots, r->gameId, true) > 0)
            {
                used_id = r->gameId;
                break;
            }
        }
    }
    if (s_hires_textures.empty()) return;
    Image_Init();
    LOG_INFO("texture pack: {} custom textures for {}", s_hires_textures.size(), used_id);
}

bool HiRes_Enabled()
{
    return !s_hires_textures.empty();
}

// HiresTexture::Shutdown / Clear
void HiRes_Shutdown()
{
    Clear();
}

// ---------------------------------------------------------------- .dds files (CustomTextureData.cpp)
namespace
{
// From https://raw.githubusercontent.com/Microsoft/DirectXTex/master/DirectXTex/DDS.h
//
// This header defines constants and structures that are useful when parsing
// DDS files.  DDS files were originally designed to use several structures
// and constants that are native to DirectDraw and are defined in ddraw.h,
// such as DDSURFACEDESC2 and DDSCAPS2.  This file defines similar
// (compatible) constants and structures so that one can use DDS files
// without needing to include ddraw.h.
//
// THIS CODE AND INFORMATION IS PROVIDED "AS IS" WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESSED OR IMPLIED, INCLUDING BUT NOT LIMITED TO
// THE IMPLIED WARRANTIES OF MERCHANTABILITY AND/OR FITNESS FOR A
// PARTICULAR PURPOSE.
//
// Copyright (c) Microsoft Corporation. All rights reserved.
//
// http://go.microsoft.com/fwlink/?LinkId=248926

#pragma pack(push, 1)

const uint32_t DDS_MAGIC = 0x20534444;  // "DDS "

struct DDS_PIXELFORMAT
{
    uint32_t dwSize;
    uint32_t dwFlags;
    uint32_t dwFourCC;
    uint32_t dwRGBBitCount;
    uint32_t dwRBitMask;
    uint32_t dwGBitMask;
    uint32_t dwBBitMask;
    uint32_t dwABitMask;
};

#define DDS_FOURCC 0x00000004  // DDPF_FOURCC
#define DDS_RGB 0x00000040     // DDPF_RGB

#define DDS_CUBEMAP_POSITIVEX 0x00000600  // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_POSITIVEX
#define DDS_CUBEMAP_NEGATIVEX 0x00000a00  // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_NEGATIVEX
#define DDS_CUBEMAP_POSITIVEY 0x00001200  // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_POSITIVEY
#define DDS_CUBEMAP_NEGATIVEY 0x00002200  // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_NEGATIVEY
#define DDS_CUBEMAP_POSITIVEZ 0x00004200  // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_POSITIVEZ
#define DDS_CUBEMAP_NEGATIVEZ 0x00008200  // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_NEGATIVEZ

#define DDS_CUBEMAP_ALLFACES                                                                       \
    (DDS_CUBEMAP_POSITIVEX | DDS_CUBEMAP_NEGATIVEX | DDS_CUBEMAP_POSITIVEY | DDS_CUBEMAP_NEGATIVEY | \
     DDS_CUBEMAP_POSITIVEZ | DDS_CUBEMAP_NEGATIVEZ)

#define DDS_CUBEMAP 0x00000200  // DDSCAPS2_CUBEMAP

#ifndef MAKEFOURCC
#define MAKEFOURCC(ch0, ch1, ch2, ch3)                                                             \
    ((uint32_t)(uint8_t)(ch0) | ((uint32_t)(uint8_t)(ch1) << 8) | ((uint32_t)(uint8_t)(ch2) << 16) | \
     ((uint32_t)(uint8_t)(ch3) << 24))
#endif /* defined(MAKEFOURCC) */

#define DDS_HEADER_FLAGS_TEXTURE 0x00001007  // DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT
#define DDS_HEADER_FLAGS_MIPMAP 0x00020000   // DDSD_MIPMAPCOUNT
#define DDS_HEADER_FLAGS_VOLUME 0x00800000   // DDSD_DEPTH

#define DDS_RESOURCE_MISC_TEXTURECUBE 0x4

struct DDS_HEADER
{
    uint32_t dwSize;
    uint32_t dwFlags;
    uint32_t dwHeight;
    uint32_t dwWidth;
    uint32_t dwPitchOrLinearSize;
    uint32_t dwDepth;  // only if DDS_HEADER_FLAGS_VOLUME is set in dwFlags
    uint32_t dwMipMapCount;
    uint32_t dwReserved1[11];
    DDS_PIXELFORMAT ddspf;
    uint32_t dwCaps;
    uint32_t dwCaps2;
    uint32_t dwCaps3;
    uint32_t dwCaps4;
    uint32_t dwReserved2;
};

struct DDS_HEADER_DXT10
{
    uint32_t dxgiFormat;
    uint32_t resourceDimension;
    uint32_t miscFlag;  // see DDS_RESOURCE_MISC_FLAG
    uint32_t arraySize;
    uint32_t miscFlags2;  // see DDS_MISC_FLAGS2
};

#pragma pack(pop)

static_assert(sizeof(DDS_HEADER) == 124, "DDS Header size mismatch");
static_assert(sizeof(DDS_HEADER_DXT10) == 20, "DDS DX10 Extended Header size mismatch");

// End of Microsoft code from DDS.h.

// RecompArch's limits
constexpr uint32_t kDDSMaxExtent = 16384;
constexpr uint32_t kDDSMaxLevels = 15;
constexpr uint32_t kDDSMaxLayers = 2048;

// How a 32-bit uncompressed file's pixels become R, G, B, A bytes
enum class DDSConversion
{
    None,          // R, G, B, A already
    Opaque,        // R, G, B, X: alpha set to 255 (as ConvertTexture_X8B8G8R8)
    SwapRB,        // B, G, R, A (as ConvertTexture_A8R8G8B8)
    SwapRBOpaque,  // B, G, R, X (as ConvertTexture_X8R8G8B8)
};

struct DDSLoadInfo
{
    uint32_t block_size = 1;
    uint32_t bytes_per_block = 4;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mip_count = 0;
    uint32_t array_size = 0;
    bool cube = false;   // marked as a cube map (DX10 miscFlag or DDSCAPS2_CUBEMAP)
    GfxFormat format = GfxFormat::RGBA8;
    size_t first_mip_offset = 0;
    DDSConversion conversion = DDSConversion::None;
};

// A .dds file read: layers x levels images, layer by layer, rows packed
struct DDSImage
{
    uint32_t width = 0, height = 0, levels = 0, layers = 0;
    bool cube = false;
    GfxFormat format = GfxFormat::RGBA8;
    std::vector<std::vector<uint8_t>> data;   // [layer * levels + level]
};

constexpr uint32_t GetBlockCount(uint32_t extent, uint32_t block_size)
{
    return std::max((extent + block_size - 1) / block_size, 1u);
}

uint32_t CalculateMipCount(uint32_t width, uint32_t height)
{
    uint32_t mip_width = width;
    uint32_t mip_height = height;
    uint32_t mip_count = 1;
    while (mip_width > 1 || mip_height > 1)
    {
        mip_width = std::max(mip_width / 2, 1u);
        mip_height = std::max(mip_height / 2, 1u);
        mip_count++;
    }
    return mip_count;
}

size_t LevelSize(const DDSLoadInfo& info, uint32_t level)
{
    const uint32_t w = std::max(info.width >> level, 1u);
    const uint32_t h = std::max(info.height >> level, 1u);
    return (size_t)GetBlockCount(w, info.block_size) * info.bytes_per_block * GetBlockCount(h, info.block_size);
}

void ConvertLevel(std::vector<uint8_t>& level, DDSConversion conversion)
{
    if (conversion == DDSConversion::None) return;
    const bool swap = conversion == DDSConversion::SwapRB || conversion == DDSConversion::SwapRBOpaque;
    const bool opaque = conversion == DDSConversion::Opaque || conversion == DDSConversion::SwapRBOpaque;
    for (size_t i = 0; i + 4 <= level.size(); i += 4)
    {
        if (swap) std::swap(level[i], level[i + 2]);
        if (opaque) level[i + 3] = 0xFF;
    }
}

// ParseDDSHeader, from memory
bool ParseDDSHeader(const uint8_t* bytes, size_t size, DDSLoadInfo* info)
{
    uint32_t magic;
    if (size < sizeof(magic)) return false;
    std::memcpy(&magic, bytes, sizeof(magic));
    if (magic != DDS_MAGIC) return false;

    DDS_HEADER header;
    size_t header_size = sizeof(header);
    if (size < sizeof(magic) + header_size) return false;
    std::memcpy(&header, bytes + sizeof(magic), header_size);
    if (header.dwSize < header_size) return false;

    // Required fields.
    if ((header.dwFlags & DDS_HEADER_FLAGS_TEXTURE) != DDS_HEADER_FLAGS_TEXTURE) return false;

    // Image should be 2D.
    if (header.dwFlags & DDS_HEADER_FLAGS_VOLUME) return false;

    info->width = header.dwWidth;
    info->height = header.dwHeight;
    if (info->width == 0 || info->height == 0 || info->width > kDDSMaxExtent || info->height > kDDSMaxExtent)
        return false;

    // Mip levels: a count of 0 is one level
    info->mip_count = 1;
    if ((header.dwFlags & DDS_HEADER_FLAGS_MIPMAP) && header.dwMipMapCount != 0) info->mip_count = header.dwMipMapCount;
    // A count larger than the size allows (or than our 15-level limit) is cut down, not refused:
    // only the levels a full chain down to 1x1 has are read, and never more than 15
    info->mip_count = std::min({ info->mip_count, kDDSMaxLevels, CalculateMipCount(info->width, info->height) });

    // A file without a DX10 header marked as a cube map must have all six faces
    const auto legacy_layers = [&]() {
        if (header.dwCaps2 & DDS_CUBEMAP)
        {
            if ((header.dwCaps2 & DDS_CUBEMAP_ALLFACES) != DDS_CUBEMAP_ALLFACES) return false;
            info->cube = true;
            info->array_size = 6;
        }
        else
        {
            info->array_size = 1;
        }
        return true;
    };

    // Handle fourcc formats vs uncompressed formats.
    const bool has_fourcc = (header.ddspf.dwFlags & DDS_FOURCC) != 0;
    if (has_fourcc)
    {
        // Handle DX10 extension header.
        uint32_t dxt10_format = 0;
        if (header.ddspf.dwFourCC == MAKEFOURCC('D', 'X', '1', '0'))
        {
            DDS_HEADER_DXT10 dxt10_header;
            if (size < sizeof(magic) + header_size + sizeof(dxt10_header)) return false;
            std::memcpy(&dxt10_header, bytes + sizeof(magic) + header_size, sizeof(dxt10_header));

            // arraySize whole cube maps (as Direct3D writes cube arrays), or arraySize layers
            info->array_size = std::max(dxt10_header.arraySize, 1u);
            if (info->array_size > kDDSMaxLayers) return false;
            if (dxt10_header.miscFlag & DDS_RESOURCE_MISC_TEXTURECUBE)
            {
                info->cube = true;
                info->array_size *= 6;
            }
            header_size += sizeof(dxt10_header);
            dxt10_format = dxt10_header.dxgiFormat;
            if (dxt10_format == 0) return false;
        }
        else if (!legacy_layers())
        {
            return false;
        }

        // the sRGB formats (72, 75, 78, 99, 29) are read as the plain ones
        if (header.ddspf.dwFourCC == MAKEFOURCC('D', 'X', 'T', '1') || dxt10_format == 71 || dxt10_format == 72)
        {
            info->format = GfxFormat::BC1;
            info->block_size = 4;
            info->bytes_per_block = 8;
        }
        else if (header.ddspf.dwFourCC == MAKEFOURCC('D', 'X', 'T', '3') || dxt10_format == 74 || dxt10_format == 75)
        {
            info->format = GfxFormat::BC2;
            info->block_size = 4;
            info->bytes_per_block = 16;
        }
        else if (header.ddspf.dwFourCC == MAKEFOURCC('D', 'X', 'T', '5') || dxt10_format == 77 || dxt10_format == 78)
        {
            info->format = GfxFormat::BC3;
            info->block_size = 4;
            info->bytes_per_block = 16;
        }
        else if (dxt10_format == 98 || dxt10_format == 99)
        {
            info->format = GfxFormat::BC7;
            info->block_size = 4;
            info->bytes_per_block = 16;
        }
        else if (dxt10_format == 28 || dxt10_format == 29)
        {
            // R8G8B8A8 (and its sRGB form): bytes already RGBA8888
            info->format = GfxFormat::RGBA8;
            info->block_size = 1;
            info->bytes_per_block = 4;
        }
        else if (dxt10_format == 87)
        {
            // B8G8R8A8: stored B, G, R, A, so red and blue are swapped on load
            // (its sRGB form 91 and the alpha-less 88 are not read)
            info->format = GfxFormat::RGBA8;
            info->block_size = 1;
            info->bytes_per_block = 4;
            info->conversion = DDSConversion::SwapRB;
        }
        else
        {
            return false;
        }
    }
    else
    {
        // 32-bit uncompressed: R, G, B, A when red is the lowest byte, else B, G, R, A
        if (!(header.ddspf.dwFlags & DDS_RGB) || header.ddspf.dwRGBBitCount != 32) return false;
        const bool rgba = header.ddspf.dwRBitMask == 0x000000ff;
        const bool opaque = header.ddspf.dwABitMask == 0;
        info->conversion = rgba ? (opaque ? DDSConversion::Opaque : DDSConversion::None)
                                : (opaque ? DDSConversion::SwapRBOpaque : DDSConversion::SwapRB);
        if (!legacy_layers()) return false;

        info->format = GfxFormat::RGBA8;
        info->block_size = 1;
        info->bytes_per_block = 4;
    }
    if (info->array_size > kDDSMaxLayers) return false;

    // D3D11 cannot handle block compressed textures where the first mip level is
    // not a multiple of the block size.
    if (info->block_size > 1 && ((info->width % info->block_size) != 0 || (info->height % info->block_size) != 0))
        return false;

    // Check for truncated or corrupted files.
    info->first_mip_offset = sizeof(magic) + header_size;
    if (info->first_mip_offset >= size) return false;

    return true;
}

// LoadDDSTexture, from memory. One layer: the levels that are whole (at least the first);
// several: every level of every layer must be there.
bool ImportDdsTextureBlob(const uint8_t* bytes, size_t size, DDSImage* image)
{
    DDSLoadInfo info;
    if (!ParseDDSHeader(bytes, size, &info)) return false;

    std::vector<size_t> level_sizes(info.mip_count);
    size_t layer_size = 0;
    for (uint32_t i = 0; i < info.mip_count; i++)
    {
        level_sizes[i] = LevelSize(info, i);
        layer_size += level_sizes[i];
    }
    const size_t available = size - info.first_mip_offset;

    uint32_t levels = info.mip_count;
    if (info.array_size == 1)
    {
        // a plain texture keeps the levels that are whole
        size_t used = 0;
        for (levels = 0; levels < info.mip_count && used + level_sizes[levels] <= available; levels++)
            used += level_sizes[levels];
        if (levels == 0) return false;
    }
    else if (layer_size * info.array_size > available)
    {
        return false;
    }

    image->width = info.width;
    image->height = info.height;
    image->levels = levels;
    image->layers = info.array_size;
    image->cube = info.cube;
    image->format = info.format;
    image->data.clear();
    image->data.reserve((size_t)levels * info.array_size);
    for (uint32_t arr_i = 0; arr_i < info.array_size; arr_i++)
    {
        // each layer's levels follow each other
        const uint8_t* level_ptr = bytes + info.first_mip_offset + layer_size * arr_i;
        for (uint32_t i = 0; i < levels; i++)
        {
            std::vector<uint8_t>& level = image->data.emplace_back(level_ptr, level_ptr + level_sizes[i]);
            ConvertLevel(level, info.conversion);
            level_ptr += level_sizes[i];
        }
    }
    return true;
}

bool IsDDS(const std::string& bytes)
{
    return bytes.size() >= 4 && std::memcmp(bytes.data(), "DDS ", 4) == 0;
}

// ---------------------------------------------------------------- making textures
bool ReadWholeFile(const fs::path& path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !f.bad();
}

// One layer of a .dds file with its own levels; null for BC where the backend has none
GfxTexture* TextureFromDDS(const DDSImage& image, uint32_t layer)
{
    if (image.format != GfxFormat::RGBA8 && !Gfx_Caps().bcTextures) return nullptr;
    std::vector<const void*> level_data(image.levels);
    for (uint32_t i = 0; i < image.levels; i++) level_data[i] = image.data[(size_t)layer * image.levels + i].data();
    return Gfx_CreateTexture(image.width, image.height, image.levels, image.format, 0, level_data.data());
}

// One RGBA8 level; with generate_mips the GPU makes the rest
GfxTexture* TextureFromRGBA(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba, bool generate_mips)
{
    const void* level_data[1] = { rgba.data() };
    return Gfx_CreateTexture(width, height, 1, GfxFormat::RGBA8, generate_mips ? (uint32_t)GfxTex_GenerateMips : 0u, level_data);
}

// HiresTexture::LoadTexture: the file is read on the first match only, and the result kept
// (also a failure)
GfxTexture* LoadHiresTexture(HiresEntry& entry, bool mipmapped)
{
    if (entry.tried) return entry.tex;
    entry.tried = true;

    const char* problem = nullptr;
    if (entry.dds)
    {
        std::string bytes;
        DDSImage image;
        if (!ReadWholeFile(entry.path, bytes))
            problem = "can't open it";
        else if (!ImportDdsTextureBlob(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), &image))
            problem = "not a .dds file RecompArch reads";
        else if (image.format != GfxFormat::RGBA8 && !Gfx_Caps().bcTextures)
            problem = "compressed, and this graphics backend has no BC formats";
        else if (!(entry.tex = TextureFromDDS(image, 0)))
            problem = "the graphics backend couldn't make it";
    }
    else
    {
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> rgba;
        if (!Image_LoadPNG(entry.path, width, height, rgba) || width == 0 || height == 0 ||
            rgba.size() < (size_t)width * height * 4)
            problem = "not a PNG file that can be read";
        else if (!(entry.tex = TextureFromRGBA(width, height, rgba, mipmapped)))
            problem = "the graphics backend couldn't make it";
    }
    if (problem) LOG_WARN("texture pack: {} not used ({})", Utf8(entry.path), problem);
    return entry.tex;
}

// Texture dumps (TextureDumper)
std::unordered_set<std::string> s_dumped_textures;
fs::path s_dump_dir;
bool s_dump_ready = false, s_dump_failed = false;
}  // namespace

// HiresTexture::Search, then the texture loaded (once) and a reference for the caller
GfxTexture* HiRes_Find(const uint8_t* data, uint32_t dataSize, const uint8_t* pal, uint32_t palSize, uint32_t fmt,
                       uint32_t w, uint32_t h, bool mipmapped)
{
    if (s_hires_textures.empty()) return nullptr;
    HiresEntry* entry = GetNameArbPair(CalculateTextureName(data, dataSize, pal, palSize, fmt, w, h, mipmapped));
    if (!entry) return nullptr;
    GfxTexture* tex = LoadHiresTexture(*entry, mipmapped);
    Gfx_AddRef(tex);
    return tex;
}

// A material texture (Dolphin's texture assets: a .dds, or any image)
GfxTexture* HiRes_TextureFromBytes(const std::string& bytes)
{
    if (IsDDS(bytes))
    {
        DDSImage image;
        if (!ImportDdsTextureBlob(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), &image)) return nullptr;
        return TextureFromDDS(image, 0);
    }
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;
    if (bytes.empty() || !Image_Decode(bytes.data(), bytes.size(), width, height, rgba)) return nullptr;
    if (width == 0 || height == 0 || rgba.size() < (size_t)width * height * 4) return nullptr;
    return TextureFromRGBA(width, height, rgba, false);
}

// A cube map or texture array: every layer of a .dds file
GfxTexture* HiRes_LayeredFromBytes(const std::string& bytes, bool cube, std::string& why)
{
    why.clear();
    if (!IsDDS(bytes))
    {
        why = "it isn't a .dds file; only .dds files can hold cube maps and texture arrays";
        return nullptr;
    }
    DDSImage image;
    if (!ImportDdsTextureBlob(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), &image))
    {
        why = "the .dds file can't be read; RecompArch reads BC1, BC2, BC3, BC7 (in whole 4x4 blocks) and 32-bit RGBA, "
              "and every layer must be complete";
        return nullptr;
    }
    if (cube && !(image.cube && image.layers == 6))
    {
        why = std::format("the .dds file isn't one cube map: it has {} layer{} and is {}marked as a cube map", image.layers,
                          image.layers == 1 ? "" : "s", image.cube ? "" : "not ");
        return nullptr;
    }
    if (image.format != GfxFormat::RGBA8 && !Gfx_Caps().bcTextures)
    {
        why = "the .dds file is compressed (BC) and this graphics card or backend can't use compressed textures; save it "
              "as 32-bit RGBA";
        return nullptr;
    }
    // (every layer has the same levels: a layered file is read whole)
    std::vector<const void*> level_data(image.data.size());
    for (size_t i = 0; i < image.data.size(); i++) level_data[i] = image.data[i].data();
    GfxTexture* tex = Gfx_CreateLayered(image.width, image.height, image.levels, image.layers, image.format,
                                        cube ? GfxTex_CubeMap : GfxTex_Array, level_data.data());
    if (!tex) why = "the graphics backend couldn't make the texture";
    return tex;
}

// TextureDumper::DumpTexture: the base level as <name>.png, once per name, never over a file
// that is there already
void HiRes_Dump(const uint8_t* data, uint32_t dataSize, const uint8_t* pal, uint32_t palSize, uint32_t fmt,
                uint32_t w, uint32_t h, bool mipmapped, const uint32_t* rgba)
{
    if (!rgba || s_dump_failed) return;
    const std::string name = HiRes_TextureName(data, dataSize, pal, palSize, fmt, w, h, mipmapped);
    if (name.empty()) return;
    if (!s_dump_ready)
    {
        if (!Region_Selected() || !Region_Current().gameId || !*Region_Current().gameId) return;
        s_dump_dir = Platform_UserDir() / "dump" / "textures" / Region_Current().gameId;
        std::error_code ec;
        fs::create_directories(s_dump_dir, ec);
        if (!fs::is_directory(s_dump_dir, ec))
        {
            LOG_WARN("texture dump: can't make {}; no textures are dumped", Utf8(s_dump_dir));
            s_dump_failed = true;
            return;
        }
        Image_Init();
        s_dump_ready = true;
        LOG_INFO("texture dump: writing textures to {}", Utf8(s_dump_dir));
    }
    if (!s_dumped_textures.insert(name).second) return;
    const fs::path file = s_dump_dir / (name + ".png");
    std::error_code ec;
    if (fs::exists(file, ec)) return;
    if (!Image_SavePNG(file, w, h, rgba)) LOG_WARN("texture dump: couldn't write {}", Utf8(file));
}
