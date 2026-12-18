// SPDX-License-Identifier: GPL-2.0-or-later
// Graphics mods, as Dolphin's (VideoCommon/GraphicsModSystem): small JSON mods that pick out
// things the game draws (a texture drawn with, an EFB copy of a size and format, 2D or 3D
// projections) and do something to them: skip drawing them, move or scale them, make an EFB
// copy at another resolution, run shaders of their own over an EFB copy (custom_pipeline), or
// log them. Dolphin ships mods that remove or fix bloom,
// depth of field and HUDs for many games (data/graphic_mods, built in); players can add their
// own in Dolphin's format.
//
// Where mods are found (as Dolphin's GraphicsModGroupConfig::Load and
// GetTextureDirectoriesWithGameId): in each of these roots, a folder named with the game ID
// (else its first three characters), and every top-level folder with a <game ID>.txt, <first
// three characters>.txt or all.txt somewhere inside; each metadata.json in those is a mod.
//   system   the built-in ones (data/graphic_mods)
//   user     the game's folder, graphic_mods/
//   dolphin  Dolphin's user folder, Load/GraphicMods/
// Which are on: the game's folder, graphic_mods.json, in Dolphin's Config/GraphicMods/<game
// ID>.json format ({"mods": [{"source", "path", "enabled", "weight"}]}); all off by default,
// and none at all while the Graphics mods setting (config.h graphicsMods) is off, as Dolphin.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// ---- the mods of a game, for the hub's list (Properties > Graphics Mods) ----

struct GraphicsModInfo
{
    std::string source;        // "system", "user", "dolphin"
    std::string path;          // its metadata.json, relative to its root (with "/")
    std::string title, author, description;
    bool enabled = false;
    // what it does that RecompArch doesn't do yet (an action it doesn't know): "" none
    std::string unsupported;
    // none of the groups it acts on is named by this game's mods (Dolphin's "All Games" mods act
    // on the groups a game's own mod names): it has nothing to do in this game
    bool nothingToDo = false;
};

std::vector<GraphicsModInfo> GraphicsMods_List(const std::string& gameId, const std::filesystem::path& gameFolder);
// Turns a mod on or off (saves graphic_mods.json); a running game takes it over (it watches
// the file)
bool GraphicsMods_SetEnabled(const std::string& gameId, const std::filesystem::path& gameFolder, const std::string& source,
                             const std::string& path, bool enabled);
// Where a player's own mods go: <game folder>/graphic_mods
std::filesystem::path GraphicsMods_UserDir(const std::filesystem::path& gameFolder);

// ---- the game's renderer (GX thread) ----

// The enabled mods of the game being played, ready to act (Dolphin's GraphicsModManager::Load);
// nothing when off. GraphicsMods_Changed: whether the setting or graphic_mods.json changed since
// (checked now and then by the renderer, which loads them again).
void GraphicsMods_Load(bool on);
bool GraphicsMods_Changed(bool on);
// Whether any mod acts on textures by name: the renderer then works out each texture's name as
// Dolphin's texture dumps name it (hires.h HiRes_TextureName)
bool GraphicsMods_WantTextureNames();
// A texture was decoded (Dolphin's OnTextureLoad: the print action logs it)
void GraphicsMods_TextureLoaded(const std::string& name);
// A draw is about to happen with these textures (Dolphin's OnDrawStarted): true = skip it
bool GraphicsMods_SkipDraw(const std::string* const* names, int count);
// The projection about to be used (row-major, column vectors, as VSConstants::proj), with the
// draw's textures: Dolphin's OnProjection / OnProjectionAndTexture (move, scale)
void GraphicsMods_Projection(bool orthographic, const std::string* const* names, int count, float proj[4][4]);
// An EFB copy of this size (in the console's pixels) and texture format (Dolphin's
// TextureFormat: the copy's base format) is about to be made (Dolphin's BeforeEFB): true = skip
// it; scaledW / scaledH come in as the size it would be made at and may be changed (scale)
bool GraphicsMods_BeforeEFB(uint32_t width, uint32_t height, uint32_t format, uint32_t& scaledW, uint32_t& scaledH);
// (XFB targets are read, as Dolphin's, but none of Dolphin's actions does anything with them)

// A material of Dolphin's custom_pipeline action (its MaterialResource for a post-EFB material,
// Assets/MaterialAsset + ShaderAsset): a shader in Dolphin's custom shader format run over an
// EFB copy, the copy as samp0, writing the new copy. Its properties are uniforms after Dolphin's
// built-in ones (source_resolution ... efb_scale), 16 bytes each; then the next material in the
// chain, run over this one's result (Dolphin's next_material_asset: a blur's second direction).
// Its shader's samplers are textures of the mod's own (Dolphin's texture assets), samp_<name>.
struct GraphicsModMaterial
{
    // One of the shader's samplers (Dolphin's RasterSurfaceShaderData::SamplerData) and the
    // texture the material gives it (its "textures", same order: TextureSamplerValue's asset):
    // a 2D texture's .png or .dds file, or a cube map's or 2D array's .dds, and its sampler
    // (Dolphin's TextureAndSamplerData; a 2D texture asset's metadata, else linear and
    // clamped). file "": the material gives none (HAS_SAMPLER_<n> 0; a 1x1 magenta texture of
    // the sampler's type is bound, Dolphin's invalid color / array / cube map texture)
    struct Sampler
    {
        std::string name;              // the shader's samp_<name>
        uint8_t type = 1;              // Dolphin's AbstractTextureType: 0 2D array, 1 2D, 2 cube map
        std::string file;              // the texture file's bytes
        uint8_t wrapU = 0, wrapV = 0;  // 0 clamp, 1 repeat, 2 mirror (GfxAddress)
        bool minLinear = true, magLinear = true, mipLinear = true;
    };
    std::string key;             // which mod and material: the compiled shaders are kept under it
    std::string uniforms;        // the properties' declarations, inside the uniform block
    std::vector<uint8_t> values; // their values, packed as the block has them
    std::string pixel;           // the shader's process_fragment (Dolphin's pixel_shader file)
    std::string vertex;          // its process_vertex ("": Dolphin's default, the copy as it is)
    std::vector<Sampler> samplers;   // at most kMaxSamplers (the copy itself is sampler 0)
    std::shared_ptr<const GraphicsModMaterial> next;
    static constexpr size_t kMaxSamplers = 7;
};
// The materials to run, in order, over the EFB copy of this size and format just made (Dolphin's
// AfterEFB, TextureCacheBase::ApplyMaterialToCacheEntry), each with its chain: none for most copies
const std::vector<const GraphicsModMaterial*>& GraphicsMods_AfterEFB(uint32_t width, uint32_t height, uint32_t format);
