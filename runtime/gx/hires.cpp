// SPDX-License-Identifier: GPL-2.0-only
// Custom texture packs in Dolphin's format (see hires.h).
#include "hires.h"
#include "gfx.h"
#include "texture_decode.h"
#include "../log.h"
#include "../region.h"
#include "../platform/compat.h"
#include "../game_folder.h"
#include "../platform/image.h"
#include "../platform/platform.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

#define FOURCC(a, b, c, d) ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) | ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))

namespace
{
// ---------------------------------------------------------------- XXH64 (seed 0 use)
constexpr uint64_t P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full, P3 = 0x165667B19E3779F9ull,
                   P4 = 0x85EBCA77C2B2AE63ull, P5 = 0x27D4EB2F165667C5ull;
inline uint64_t Rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
inline uint64_t Rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }
inline uint32_t Rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
inline uint64_t Round(uint64_t acc, uint64_t in) { acc += in * P2; acc = Rotl(acc, 31); return acc * P1; }
inline uint64_t Merge(uint64_t acc, uint64_t v) { acc ^= Round(0, v); return acc * P1 + P4; }

uint64_t XXH64(const uint8_t* p, size_t len, uint64_t seed = 0)
{
    const uint8_t* end = p + len;
    uint64_t h;
    if (len >= 32)
    {
        uint64_t v1 = seed + P1 + P2, v2 = seed + P2, v3 = seed, v4 = seed - P1;
        const uint8_t* limit = end - 32;
        do
        {
            v1 = Round(v1, Rd64(p)); v2 = Round(v2, Rd64(p + 8)); v3 = Round(v3, Rd64(p + 16)); v4 = Round(v4, Rd64(p + 24));
            p += 32;
        } while (p <= limit);
        h = Rotl(v1, 1) + Rotl(v2, 7) + Rotl(v3, 12) + Rotl(v4, 18);
        h = Merge(h, v1); h = Merge(h, v2); h = Merge(h, v3); h = Merge(h, v4);
    }
    else
        h = seed + P5;
    h += len;
    while (p + 8 <= end) { h ^= Round(0, Rd64(p)); h = Rotl(h, 27) * P1 + P4; p += 8; }
    if (p + 4 <= end) { h ^= (uint64_t)Rd32(p) * P1; h = Rotl(h, 23) * P2 + P3; p += 4; }
    while (p < end) { h ^= (*p++) * P5; h = Rotl(h, 11) * P1; }
    h ^= h >> 33; h *= P2; h ^= h >> 29; h *= P3; h ^= h >> 32;
    return h;
}

std::unordered_map<std::string, fs::path> s_files;                    // lowercase name -> file
std::unordered_map<std::string, GfxTexture*> s_loaded;   // name -> texture (nullptr = failed)

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

void Scan(const fs::path& dir)
{
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        if (ec) break;
        if (!it->is_regular_file(ec)) continue;
        std::string ext = Lower(it->path().extension().string());
        if (ext != ".png" && ext != ".dds") continue;
        std::string stem = Lower(it->path().stem().string());
        if (stem.rfind("tex1_", 0) != 0 || stem.find("_mip") != std::string::npos) continue;
        // .dds preferred over .png when both exist
        auto [pos, inserted] = s_files.emplace(stem, it->path());
        if (!inserted && ext == ".dds") pos->second = it->path();
    }
}

// (pitches: each level's rows are packed, as gfx.h takes them)
GfxTexture* MakeTexture(uint32_t w, uint32_t h, GfxFormat fmt, const std::vector<std::vector<uint8_t>>& levels, bool genMips)
{
    if (fmt != GfxFormat::RGBA8 && !Gfx_Caps().bcTextures) return nullptr;   // (a backend without BC formats)
    std::vector<const void*> ptrs;
    for (auto& l : levels) ptrs.push_back(l.data());
    return Gfx_CreateTexture(w, h, genMips ? 1 : (uint32_t)levels.size(), fmt, genMips ? GfxTex_GenerateMips : 0, ptrs.data());
}

GfxTexture* LoadPNG(const fs::path& path, bool mipmapped)
{
    uint32_t w = 0, h = 0;
    std::vector<std::vector<uint8_t>> lv(1);
    if (!Image_LoadPNG(path, w, h, lv[0])) return nullptr;
    return MakeTexture(w, h, GfxFormat::RGBA8, lv, mipmapped);
}

// A .dds file's pixels: its size, format and levels, for each of its layers (a cube map's six
// faces or an array's slices; one for a plain texture)
struct DDSData
{
    uint32_t w = 0, h = 0, layers = 1;
    bool cube = false;                              // a cube map (layers 6 per cube)
    GfxFormat fmt = GfxFormat::RGBA8;
    std::vector<std::vector<std::vector<uint8_t>>> layer;   // [layer][level], rows packed
};

// Minimal DDS reader: BC1/BC2/BC3/BC7 (FourCC or DX10 header) and RGBA8, with mips, and the
// layers of cube maps (DDSCAPS2_CUBEMAP with all six faces, or a DX10 header's
// TEXTURECUBE flag) and arrays (a DX10 header's arraySize), as Dolphin's ParseDDSHeader /
// LoadDDSTexture (Assets/CustomTextureData.cpp) read them: each layer's levels one after
// the other. (Dolphin takes a DX10 header's arraySize as the layer count even for a cube map;
// here a DX10 cube's count is arraySize * 6, as Direct3D's own files write them.) A plain
// texture may have fewer levels in the file than its header says (the rest dropped); a layered
// one must have all of them
bool ParseDDS(const std::vector<uint8_t>& d, DDSData& out)
{
    // DXGI format numbers (a DDS file's DX10 header names its format by them)
    enum : uint32_t { RGBA8 = 28, RGBA8_SRGB = 29, BC1 = 71, BC1_SRGB = 72, BC2 = 74, BC2_SRGB = 75, BC3 = 77, BC3_SRGB = 78,
                      BGRA8 = 87, BC7 = 98, BC7_SRGB = 99 };
    if (d.size() < 128 || memcmp(d.data(), "DDS ", 4) != 0) return false;
    auto u32 = [&](size_t o) { return Rd32(d.data() + o); };
    uint32_t h = u32(12), w = u32(16), mips = std::max(1u, u32(28));
    // (sizes a GPU takes: the file's own could make the level sizes below wrap around in
    // 32 bits, and a size that wrapped small passes the check against the file)
    if (w == 0 || h == 0 || w > 16384 || h > 16384) return false;
    mips = std::min(mips, 15u);
    uint32_t pfFlags = u32(80), fourcc = u32(84), bpp = u32(88);
    const uint32_t caps2 = u32(112);
    size_t off = 128;
    uint32_t dxgi = 0, layers = 1;
    bool cube = false;
    if (pfFlags & 4)
    {
        if (fourcc == FOURCC('D', 'X', 'T', '1')) dxgi = BC1;
        else if (fourcc == FOURCC('D', 'X', 'T', '3')) dxgi = BC2;
        else if (fourcc == FOURCC('D', 'X', 'T', '5')) dxgi = BC3;
        else if (fourcc == FOURCC('D', 'X', '1', '0') && d.size() >= 148)
        {
            dxgi = u32(128);
            // DDS_HEADER_DXT10: dxgiFormat, resourceDimension, miscFlag (4: TEXTURECUBE), arraySize
            cube = u32(136) & 4;
            layers = std::max(1u, u32(140)) * (cube ? 6 : 1);
            off = 148;
        }
    }
    else if ((pfFlags & 0x40) && bpp == 32)
        dxgi = u32(92) == 0xFF ? RGBA8 : BGRA8;
    // a cube map without a DX10 header: DDSCAPS2_CUBEMAP, and all six faces (Dolphin refuses
    // one with some missing: DDS_CUBEMAP_ALLFACES)
    if (off == 128 && (caps2 & 0x200))
    {
        if ((caps2 & 0xFE00) != 0xFE00) return false;
        cube = true;
        layers = 6;
    }
    if (layers > 2048) return false;   // (Direct3D 11's most)
    // (sRGB files are read as plain: the GX textures they replace aren't sRGB either)
    GfxFormat fmt;
    uint32_t blockBytes = 0;
    switch (dxgi)
    {
    case BC1: case BC1_SRGB: fmt = GfxFormat::BC1; blockBytes = 8; break;
    case BC2: case BC2_SRGB: fmt = GfxFormat::BC2; blockBytes = 16; break;
    case BC3: case BC3_SRGB: fmt = GfxFormat::BC3; blockBytes = 16; break;
    case BC7: case BC7_SRGB: fmt = GfxFormat::BC7; blockBytes = 16; break;
    case RGBA8: case RGBA8_SRGB: case BGRA8: fmt = GfxFormat::RGBA8; break;
    default: return false;
    }
    bool bc = blockBytes != 0;
    out = DDSData{};
    out.w = w;
    out.h = h;
    out.fmt = fmt;
    out.cube = cube;
    out.layers = layers;
    out.layer.resize(layers);
    for (uint32_t a = 0; a < layers; a++)
    {
        std::vector<std::vector<uint8_t>>& lv = out.layer[a];
        uint32_t lw = w, lh = h;
        for (uint32_t i = 0; i < mips; i++)
        {
            uint32_t pitch = bc ? std::max(1u, (lw + 3) / 4) * blockBytes : lw * 4;
            uint32_t rows = bc ? std::max(1u, (lh + 3) / 4) : lh;
            size_t size = (size_t)pitch * rows;
            if (off + size > d.size())
            {
                if (layers > 1) return false;   // (a layer cut short: the next ones would be wrong)
                break;
            }
            lv.emplace_back(d.begin() + off, d.begin() + off + size);
            if (dxgi == BGRA8)   // B, G, R, A -> R, G, B, A
                for (size_t p = 0; p + 3 < lv.back().size(); p += 4) std::swap(lv.back()[p], lv.back()[p + 2]);
            off += size;
            lw = std::max(1u, lw / 2);
            lh = std::max(1u, lh / 2);
        }
        if (lv.empty()) return false;
    }
    return true;
}

// A plain texture from a .dds file (its first layer, for a file that has more)
GfxTexture* DDSFromBytes(const std::vector<uint8_t>& d)
{
    DDSData dds;
    if (!ParseDDS(d, dds)) return nullptr;
    return MakeTexture(dds.w, dds.h, dds.fmt, dds.layer[0], false);
}

GfxTexture* LoadDDS(const fs::path& path)
{
    std::ifstream f(path, std::ios::binary);
    return DDSFromBytes(std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()));
}
}   // namespace

GfxTexture* HiRes_TextureFromBytes(const std::string& bytes)
{
    if (bytes.size() >= 4 && !memcmp(bytes.data(), "DDS ", 4))
        return DDSFromBytes(std::vector<uint8_t>(bytes.begin(), bytes.end()));
    uint32_t w = 0, h = 0;
    std::vector<std::vector<uint8_t>> lv(1);
    if (!Image_Decode(bytes.data(), bytes.size(), w, h, lv[0])) return nullptr;
    return MakeTexture(w, h, GfxFormat::RGBA8, lv, false);
}

GfxTexture* HiRes_LayeredFromBytes(const std::string& bytes, bool cube, std::string& why)
{
    DDSData dds;
    if (bytes.size() < 4 || memcmp(bytes.data(), "DDS ", 4) != 0)
    {
        // (Dolphin: "PNG is not supported for texture type" other than 2D)
        why = "only a .dds file can hold a cube map or a texture array";
        return nullptr;
    }
    if (!ParseDDS(std::vector<uint8_t>(bytes.begin(), bytes.end()), dds))
    {
        why = "the .dds file couldn't be read (a format RecompArch reads: BC1/2/3/7 or RGBA8, every layer whole)";
        return nullptr;
    }
    if (cube && (!dds.cube || dds.layers != 6))
    {
        why = std::format("the .dds file isn't one cube map ({} layers{})", dds.layers, dds.cube ? "" : ", not marked as a cube map");
        return nullptr;
    }
    if (dds.fmt != GfxFormat::RGBA8 && !Gfx_Caps().bcTextures)
    {
        why = "its compressed format isn't supported by this graphics card";
        return nullptr;
    }
    // every layer with the same levels (the fewest any has: a layer's file data is whole, so
    // they all have the header's count)
    size_t levels = dds.layer[0].size();
    for (const auto& l : dds.layer) levels = std::min(levels, l.size());
    std::vector<const void*> data;
    for (const auto& l : dds.layer)
        for (size_t i = 0; i < levels; i++) data.push_back(l[i].data());
    GfxTexture* t = Gfx_CreateLayered(dds.w, dds.h, (uint32_t)levels, dds.layers, dds.fmt, cube ? GfxTex_CubeMap : GfxTex_Array,
                                      data.data());
    if (!t) why = "the graphics backend couldn't make it";
    return t;
}

void HiRes_Init(const std::string& configuredDir)
{
    std::vector<fs::path> roots;
    if (!configuredDir.empty())
        roots.push_back(configuredDir);
    else
    {
        fs::path user = Platform_UserDir();   // the exe directory on Windows
        if (GameFolder_PerGame()) roots.push_back(GameFolder_Current() / "textures");   // the hub: the game's folder
        roots.push_back(user / "textures");
        roots.push_back(user / "game" / "textures");
        roots.push_back(user / ".." / "game" / "textures");
        if (fs::path dolphin = Platform_DolphinTextureDir(); !dolphin.empty()) roots.push_back(dolphin);
    }
    // the installed release's pack (Dolphin's folder names: game ID, its first four or three
    // characters); else another release's of the same game: the textures are the same
    std::error_code ec;
    // (no game: a FIFO recording playing, gx/fifo_record.h; packs are a game's)
    if (!Region_Selected()) return;
    std::string id = Region_Current().gameId;
    std::vector<std::string> ids = { id, id.substr(0, 4), id.substr(0, 3) };
    for (size_t k = 0; k < kReleaseCount; k++)
        if (kReleases[k]->gameInfo == Region_Current().gameInfo && kReleases[k]->gameId != id)
            ids.push_back(kReleases[k]->gameId);
    for (size_t own = 3, i = 0; i < ids.size() && (i < own || s_files.empty()); i++)
        for (auto& r : roots)
            if (fs::is_directory(r / ids[i], ec)) Scan(r / ids[i]);
    if (s_files.empty()) return;
    Image_Init();
    LOG_INFO("texture pack: {} replacement textures", s_files.size());
}

bool HiRes_Enabled() { return !s_files.empty(); }

void HiRes_Shutdown()
{
    for (auto& [name, tex] : s_loaded) Gfx_Release(tex);   // (textures still in use keep their own reference)
    s_loaded.clear();
    s_files.clear();
}

// Dolphin's texture names for this texture: [0] exact, [1] palette wildcard (CI only).
static void MakeNames(const uint8_t* data, uint32_t dataSize, const uint8_t* tlut, uint32_t tlutSize, uint32_t fmt, uint32_t w, uint32_t h,
                      bool mipmapped, std::string names[2])
{
    // Palette range actually referenced, exactly as Dolphin computes it (including its
    // byte-swap quirk for C14X2).
    uint32_t palSize = fmt == TF_C4 ? 32 : fmt == TF_C8 ? 512 : fmt == TF_C14X2 ? 32768 : 0;
    uint64_t tlutHash = 0;
    if (palSize)
    {
        uint32_t mn = 0xFFFF, mx = 0;
        if (fmt == TF_C4)
            for (uint32_t i = 0; i < dataSize; i++) { mn = std::min({ mn, data[i] & 15u, (uint32_t)data[i] >> 4 }); mx = std::max({ mx, data[i] & 15u, (uint32_t)data[i] >> 4 }); }
        else if (fmt == TF_C8)
            for (uint32_t i = 0; i < dataSize; i++) { mn = std::min(mn, (uint32_t)data[i]); mx = std::max(mx, (uint32_t)data[i]); }
        else
            for (uint32_t i = 0; i < dataSize; i += 2) { uint32_t v = _byteswap_ushort(data[i]) & 0x3FFF; mn = std::min(mn, v); mx = std::max(mx, v); }
        uint32_t used = 2 * (mx + 1 - mn);
        if (2 * mn + used > tlutSize) return;
        tlutHash = XXH64(tlut + 2 * mn, used);
    }
    std::string base = std::format("tex1_{}x{}{}_{:016x}", w, h, mipmapped ? "_m" : "", XXH64(data, dataSize));
    if (palSize)
    {
        names[0] = std::format("{}_{:016x}_{}", base, tlutHash, fmt);
        names[1] = std::format("{}_$_{}", base, fmt);
    }
    else
        names[0] = std::format("{}_{}", base, fmt);
}

std::string HiRes_TextureName(const uint8_t* data, uint32_t dataSize, const uint8_t* tlut, uint32_t tlutSize, uint32_t fmt,
                              uint32_t w, uint32_t h, bool mipmapped)
{
    std::string names[2];
    MakeNames(data, dataSize, tlut, tlutSize, fmt, w, h, mipmapped, names);
    return names[0];
}

GfxTexture* HiRes_Find(const uint8_t* data, uint32_t dataSize, const uint8_t* tlut, uint32_t tlutSize, uint32_t fmt, uint32_t w,
                       uint32_t h, bool mipmapped)
{
    std::string names[2];
    MakeNames(data, dataSize, tlut, tlutSize, fmt, w, h, mipmapped, names);
    for (auto& n : names)
    {
        if (n.empty()) continue;
        auto f = s_files.find(n);
        if (f == s_files.end()) continue;
        auto l = s_loaded.find(n);
        GfxTexture* srv;
        if (l != s_loaded.end())
            srv = l->second;
        else
        {
            bool dds = Lower(f->second.extension().string()) == ".dds";
            srv = dds ? LoadDDS(f->second) : LoadPNG(f->second, mipmapped);
            if (!srv) LOG_WARN("texture pack: failed to load {}", f->second.string());
            s_loaded[n] = srv;
        }
        Gfx_AddRef(srv);
        return srv;
    }
    return nullptr;
}

bool g_dumpTextures = false;

void HiRes_Dump(const uint8_t* data, uint32_t dataSize, const uint8_t* tlut, uint32_t tlutSize, uint32_t fmt, uint32_t w, uint32_t h,
                bool mipmapped, const uint32_t* rgba)
{
    static std::unordered_map<std::string, bool> done;
    static fs::path dir;
    if (dir.empty())
    {
        dir = Platform_UserDir() / "dump" / "textures" / Region_Current().gameId;
        std::error_code ec;
        fs::create_directories(dir, ec);
        Image_Init();
    }
    std::string names[2];
    MakeNames(data, dataSize, tlut, tlutSize, fmt, w, h, mipmapped, names);
    if (names[0].empty() || done[names[0]]) return;
    done[names[0]] = true;
    Image_SavePNG(dir / (names[0] + ".png"), w, h, rgba);
}
