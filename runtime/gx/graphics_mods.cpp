// SPDX-License-Identifier: GPL-3.0-or-later
// Graphics mods (graphics_mods.h), following Dolphin's VideoCommon/GraphicsModSystem: its mod
// and group files (Config/GraphicsMod.cpp, GraphicsModGroup.cpp, GraphicsTarget.cpp), its
// manager that ties each feature's action to its group's targets (Runtime/GraphicsModManager.cpp)
// and its actions (Runtime/Actions: skip, move, scale, print, custom_pipeline; the last one's
// materials from the mod's assets as Assets/MaterialAsset.cpp and ShaderAsset.cpp read them).
#include "graphics_mods.h"
#include "../config.h"
#include "../game_folder.h"
#include "../install/releases.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../region.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <functional>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <unordered_map>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace
{
struct BuiltInModFile
{
    const char* path;              // relative to data/graphic_mods, with "/"
    const unsigned char* data;
    size_t size;
};
#include "graphic_mods.inc"   // (kBuiltInModFiles: cmake/graphic_mods.cmake)

// A member's text, "" when it isn't there or isn't text. (json::value throws when it is there with
// another type, and these files are read as the game starts: one wrong value in a mod's metadata.json
// ended the program.)
std::string Text(const json& j, const char* key)
{
    if (!j.is_object()) return {};
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string U8(const fs::path& p)
{
    std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

// ---- finding a game's mods ----

// A root of mods: its files (relative paths with "/") and how to read one
struct ModRoot
{
    std::string source;
    fs::path dir;   // on disk (empty: the built-in files)
    std::vector<std::string> files;
    std::string Read(const std::string& rel) const
    {
        if (dir.empty())
        {
            for (const BuiltInModFile& f : kBuiltInModFiles)
                if (rel == f.path) return std::string((const char*)f.data, f.size);
            return {};
        }
        const fs::path file = dir / fs::path(std::u8string(rel.begin(), rel.end()));
        std::error_code ec;
        if (!fs::is_regular_file(file, ec)) return {};   // (a folder opens as a file on Linux, and reading it throws)
        std::ifstream in(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    }
};

std::vector<ModRoot> Roots(const fs::path& gameFolder)
{
    std::vector<ModRoot> roots;
    ModRoot sys;
    sys.source = "system";
    for (const BuiltInModFile& f : kBuiltInModFiles) sys.files.push_back(f.path);
    roots.push_back(std::move(sys));
    auto disk = [&](const char* source, const fs::path& dir) {
        std::error_code ec;
        if (dir.empty() || !fs::is_directory(dir, ec)) return;
        ModRoot r;
        r.source = source;
        r.dir = dir;
        for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        {
            std::string ext = U8(it->path().extension());
            for (char& c : ext) c = (char)tolower((unsigned char)c);
            if (it->is_regular_file(ec) && (ext == ".json" || ext == ".txt"))
            {
                std::string rel = U8(fs::relative(it->path(), dir, ec).generic_u8string());
                r.files.push_back(rel);
            }
        }
        roots.push_back(std::move(r));
    };
    disk("user", GraphicsMods_UserDir(gameFolder));
    if (fs::path d = Platform_DolphinUserDir(); !d.empty()) disk("dolphin", d / "Load" / "GraphicMods");
    return roots;
}

// The metadata.json files of a root that are for this game (Dolphin's
// GetTextureDirectoriesWithGameId and GraphicsModGroupConfig::Load's search)
std::vector<std::string> GameMods(const ModRoot& root, const std::string& gameId)
{
    auto top = [](const std::string& rel) { return rel.substr(0, rel.find('/')); };
    auto stem = [](const std::string& rel) {
        std::string name = rel.substr(rel.rfind('/') + 1);
        return name.substr(0, name.rfind('.'));
    };
    std::set<std::string> dirs;
    // a folder named with the game ID, else its first three characters
    bool exact = false;
    for (const std::string& f : root.files) exact |= f.find('/') != std::string::npos && top(f) == gameId;
    for (const std::string& f : root.files)
        if (f.find('/') != std::string::npos && top(f) == (exact ? gameId : gameId.substr(0, 3))) dirs.insert(top(f));
    // folders with a <game ID>.txt, <first three>.txt or all.txt anywhere inside
    for (const std::string& f : root.files)
    {
        if (f.find('/') == std::string::npos || f.size() < 4 || f.compare(f.size() - 4, 4, ".txt") != 0) continue;
        std::string s = stem(f);
        if (s == gameId || s == gameId.substr(0, 3) || s == "all") dirs.insert(top(f));
    }
    std::vector<std::string> out;
    for (const std::string& f : root.files)
        if (f.find('/') != std::string::npos && dirs.count(top(f)) && stem(f) == "metadata" &&
            f.compare(f.size() - 5, 5, ".json") == 0)
            out.push_back(f);
    return out;
}

// ---- a mod's file (Dolphin's GraphicsModConfig / GraphicsTargetGroupConfig / feature) ----

enum class TargetKind { DrawStarted, LoadTexture, CreateTexture, EFB, XFB, Projection };
struct Target
{
    TargetKind kind;
    std::string texture;           // texture name (texture targets; projections: optional)
    bool hasTexture = false;
    uint32_t width = 0, height = 0, format = 0;   // EFB / XFB
    bool orthographic = false;     // projections: 2d
};
struct Feature
{
    std::string group, action;
    json data;
};
struct Mod
{
    std::string source, path;
    json assets;                                     // its "assets" (custom_pipeline's materials and shaders)
    std::function<std::string(const std::string&)> read;   // a file of its root, by path relative to it
    std::string title, author, description;
    std::vector<std::pair<std::string, std::vector<Target>>> groups;
    std::vector<Feature> features;
    bool enabled = false;
    int weight = 0;
};

// "efb1_n000000_32x32_1", "efb1_32x32_1": its size and format (Dolphin's
// DeserializeFBTargetFromConfig; the copy count after _n is left out)
bool ParseFB(const std::string& name, Target& t)
{
    // the first "_<width>x<height>_<format>" that the name ends after, or goes on from with '_'
    // (by hand, not with std::regex and std::stoul: those overflow the stack on a very long name and
    // throw on a number that is too big)
    auto number = [&](size_t& at, uint32_t& value) {
        const size_t from = at;
        uint64_t n = 0;
        for (; at < name.size() && name[at] >= '0' && name[at] <= '9'; at++)
            n = std::min<uint64_t>(n * 10 + (uint64_t)(name[at] - '0'), 1ull << 32);
        value = (uint32_t)n;
        return at > from && n <= 0xFFFFFFFFull;
    };
    for (size_t start = name.find('_'); start != std::string::npos; start = name.find('_', start + 1))
    {
        size_t at = start + 1;
        uint32_t w, h, f;
        if (!number(at, w) || at >= name.size() || name[at++] != 'x') continue;
        if (!number(at, h) || at >= name.size() || name[at++] != '_') continue;
        if (!number(at, f) || (at < name.size() && name[at] != '_')) continue;
        t.width = w;
        t.height = h;
        t.format = f;
        return true;
    }
    return false;
}

// A texture_filename as Dolphin keeps it: EFB/XFB names without their copy count
// (ExtractTextureFilenameForConfig)
std::string TextureName(std::string name)
{
    if (name.rfind("efb1", 0) == 0 || name.rfind("xfb1", 0) == 0)
    {
        size_t n = name.find("_n");
        if (n != std::string::npos)
        {
            size_t after = name.find('_', n + 2);
            name.erase(n, after == std::string::npos ? std::string::npos : after - n);
        }
    }
    return name;
}

bool ParseTarget(const json& j, Target& t)
{
    if (!j.is_object() || !j.contains("type") || !j["type"].is_string()) return false;
    std::string type = j["type"];
    std::string tex = j.contains("texture_filename") && j["texture_filename"].is_string() ? j["texture_filename"].get<std::string>() : "";
    if (type == "draw_started" || type == "load_texture" || type == "create_texture")
    {
        if (tex.empty()) return false;
        t.kind = type == "draw_started" ? TargetKind::DrawStarted : type == "load_texture" ? TargetKind::LoadTexture : TargetKind::CreateTexture;
        t.texture = TextureName(tex);
        t.hasTexture = true;
        return true;
    }
    if (type == "efb" || type == "xfb")
    {
        t.kind = type == "efb" ? TargetKind::EFB : TargetKind::XFB;
        return ParseFB(tex, t);
    }
    if (type == "projection")
    {
        t.kind = TargetKind::Projection;
        if (!tex.empty())
        {
            t.texture = TextureName(tex);
            t.hasTexture = true;
        }
        if (!j.contains("value") || !j["value"].is_string()) return false;
        std::string v = j["value"];
        if (v != "2d" && v != "3d") return false;
        t.orthographic = v == "2d";
        return true;
    }
    return false;
}

bool ParseMod(const std::string& text, Mod& m)
{
    json j = json::parse(text, nullptr, false, true);
    if (j.is_discarded() || !j.is_object()) return false;
    if (j.contains("meta") && j["meta"].is_object())
    {
        const json& meta = j["meta"];
        auto str = [&](const char* k) { return meta.contains(k) && meta[k].is_string() ? meta[k].get<std::string>() : std::string(); };
        m.title = str("title");
        m.author = str("author");
        m.description = str("description");
    }
    // (as Dolphin: a group or feature that isn't right makes the whole mod not load)
    if (j.contains("groups") && j["groups"].is_array())
        for (const json& g : j["groups"])
        {
            if (!g.is_object() || !g.contains("name") || !g["name"].is_string()) return false;
            std::vector<Target> targets;
            if (g.contains("targets") && g["targets"].is_array())
                for (const json& tj : g["targets"])
                {
                    Target t;
                    if (!ParseTarget(tj, t)) return false;
                    targets.push_back(std::move(t));
                }
            m.groups.emplace_back(g["name"].get<std::string>(), std::move(targets));
        }
    if (j.contains("features") && j["features"].is_array())
        for (const json& f : j["features"])
        {
            if (!f.is_object() || !f.contains("group") || !f["group"].is_string() || !f.contains("action") ||
                !f["action"].is_string())
                return false;
            m.features.push_back({ f["group"], f["action"], f.contains("action_data") ? f["action_data"] : json() });
        }
    if (j.contains("assets") && j["assets"].is_array()) m.assets = j["assets"];
    return true;
}

// ---- which are on (Dolphin's Config/GraphicMods/<game ID>.json) ----

fs::path ProfilePath(const fs::path& gameFolder) { return gameFolder / "graphic_mods.json"; }

json ReadProfile(const fs::path& gameFolder)
{
    std::ifstream in(ProfilePath(gameFolder), std::ios::binary);
    if (!in) return json::object();
    json j = json::parse(in, nullptr, false, true);
    return j.is_object() ? j : json::object();
}

// Every mod of the game, with its enabled state and weight from the profile, in Dolphin's order
// (weight, then as found)
std::vector<Mod> LoadMods(const std::string& gameId, const fs::path& gameFolder)
{
    json profile = ReadProfile(gameFolder);
    std::vector<Mod> mods;
    for (const ModRoot& root : Roots(gameFolder))
        for (const std::string& path : GameMods(root, gameId))
        {
            Mod m;
            if (!ParseMod(root.Read(path), m))
            {
                LOG_WARN("graphics mod {} ({}): its metadata.json couldn't be read", path, root.source);
                continue;
            }
            m.source = root.source;
            m.path = path;
            m.read = [root](const std::string& rel) { return root.Read(rel); };
            if (m.title.empty()) m.title = path.substr(0, path.find('/'));
            if (profile.contains("mods") && profile["mods"].is_array())
                for (const json& p : profile["mods"])
                    if (Text(p, "source") == m.source && Text(p, "path") == m.path)
                    {
                        m.enabled = p.contains("enabled") && p["enabled"].is_boolean() && p["enabled"].get<bool>();
                        m.weight = p.contains("weight") && p["weight"].is_number_integer() ? p["weight"].get<int>() : 0;
                    }
            mods.push_back(std::move(m));
        }
    std::stable_sort(mods.begin(), mods.end(), [](const Mod& a, const Mod& b) { return a.weight < b.weight; });
    return mods;
}

// ---- the actions (Dolphin's Runtime/Actions) ----

struct Action
{
    enum Kind { Skip, Move, Scale, Print, CustomPipeline } kind;
    float x = 0, y = 0, z = 0;   // move: the offset; scale: the factors (missing: 0, as Dolphin's)
    std::string mod;             // (for the print action's lines)
    std::shared_ptr<const GraphicsModMaterial> material;   // custom_pipeline: its first material
};

const char* Unsupported(const std::string& action)
{
    if (action == "skip" || action == "move" || action == "scale" || action == "print" || action == "custom_pipeline")
        return nullptr;
    return "an action RecompArch doesn't know";
}

// ---- custom_pipeline's materials (Dolphin's MaterialAsset / RasterSurfaceShaderAsset) ----

// An asset of the mod by name: its "data" (file names relative to the mod's folder), or null
const json* Asset(const Mod& m, const std::string& name)
{
    for (const json& a : m.assets)
        if (Text(a, "name") == name && a.contains("data") && a["data"].is_object()) return &a["data"];
    return nullptr;
}

// A file an asset names, relative to the mod's folder ("../../All Games Blurred Bloom/...": the
// De Blob mods share the All Games ones'), read from the mod's root
std::string AssetFile(const Mod& m, const json& data, const char* key)
{
    if (!data.contains(key) || !data[key].is_string()) return {};
    const std::string dir = m.path.substr(0, m.path.rfind('/') + 1);
    // (as UTF-8, the way the root's files are listed)
    const std::string named = dir + data[key].get<std::string>();
    const fs::path rel = fs::path(std::u8string(named.begin(), named.end())).lexically_normal();
    // (inside the mods' folder only: not above it, nor on another drive)
    if (rel.empty() || rel.has_root_path() || *rel.begin() == "..")
    {
        LOG_WARN("graphics mod '{}': a file it names is outside the mods folder; not read: {}", m.title, named);
        return {};
    }
    return m.read(U8(rel.generic_u8string()));
}

// How many 4-byte parts a property type has, and the GLSL type of each (Dolphin's ShaderProperty:
// int, int2-4, float, float2-4, rgb, rgba, bool); 0: not a type Dolphin has
uint32_t PropertyParts(const std::string& type, const char*& glsl)
{
    if (type == "bool") { glsl = "bool"; return 1; }
    if (type == "int") { glsl = "int"; return 1; }
    if (type == "float") { glsl = "float"; return 1; }
    if (type == "rgb") { glsl = "float"; return 3; }
    if (type == "rgba") { glsl = "float"; return 4; }
    if (type.size() == 4 && type.starts_with("int") && type[3] >= '2' && type[3] <= '4') { glsl = "int"; return type[3] - '0'; }
    if (type.size() == 6 && type.starts_with("float") && type[5] >= '2' && type[5] <= '4') { glsl = "float"; return type[5] - '0'; }
    return 0;
}

// One material and the chain after it (depth: how far down the chain, against loops)
std::shared_ptr<GraphicsModMaterial> LoadMaterial(const Mod& m, const std::string& name, int depth, std::string& why)
{
    if (depth > 8)
    {
        why = "its materials go round in a loop";
        return nullptr;
    }
    const json* data = Asset(m, name);
    if (!data)
    {
        why = "it has no asset named '" + name + "'";
        return nullptr;
    }
    json mat = json::parse(AssetFile(m, *data, "metadata"), nullptr, false, true);
    if (!mat.is_object() || !mat.contains("shader_asset") || !mat["shader_asset"].is_string())
    {
        why = "its material '" + name + "' couldn't be read";
        return nullptr;
    }
    const std::string shaderName = mat["shader_asset"];
    const json* sdata = Asset(m, shaderName);
    if (!sdata)
    {
        why = "it has no shader asset named '" + shaderName + "'";
        return nullptr;
    }
    json shader = json::parse(AssetFile(m, *sdata, "metadata"), nullptr, false, true);
    auto out = std::make_shared<GraphicsModMaterial>();
    out->key = m.source + ":" + m.path + ":" + name;
    out->pixel = AssetFile(m, *sdata, "pixel_shader");
    out->vertex = AssetFile(m, *sdata, "vertex_shader");
    if (!shader.is_object() || out->pixel.empty())
    {
        why = "its shader '" + shaderName + "' couldn't be read";
        return nullptr;
    }
    // the shader's properties declare the uniforms (Dolphin's WriteAsShaderCode: each padded to
    // four parts); the material's, in the same order, give their values (WriteToMemory: 16 bytes)
    const json props = shader.contains("properties") && shader["properties"].is_array() ? shader["properties"] : json::array();
    const json values = mat.contains("properties") && mat["properties"].is_array() ? mat["properties"] : json::array();
    for (size_t i = 0; i < props.size(); i++)
    {
        const json& p = props[i];
        const char* glsl = nullptr;
        const std::string type = Text(p, "type");
        const uint32_t parts = PropertyParts(type, glsl);
        const std::string code = Text(p, "code_name");
        if (!parts || code.empty())
        {
            why = "its shader '" + shaderName + "' has a property RecompArch doesn't know (" + type + ")";
            return nullptr;
        }
        out->uniforms += parts == 1 ? std::format("{} {};\n", glsl, code) : std::format("{}{} {};\n", glsl, parts, code);
        for (uint32_t k = parts; k < 4; k++) out->uniforms += std::format("{} {}_padding_{};\n", glsl, code, k + 1);
        // the value: the material's, else the shader's default
        const json* v = i < values.size() && values[i].is_object() && values[i].contains("value") ? &values[i]["value"]
                        : p.contains("default") ? &p["default"] : nullptr;
        uint8_t bytes[16] = {};
        for (uint32_t k = 0; k < parts; k++)
        {
            const json* e = v && v->is_array() ? (k < v->size() ? &(*v)[k] : nullptr) : v;
            if (!e) continue;
            if (!strcmp(glsl, "float"))
            {
                const float f = e->is_number() ? e->get<float>() : 0.0f;
                memcpy(bytes + 4 * k, &f, 4);
            }
            else
            {
                const int32_t n = e->is_boolean() ? (e->get<bool>() ? 1 : 0) : e->is_number() ? e->get<int32_t>() : 0;
                memcpy(bytes + 4 * k, &n, 4);
            }
        }
        out->values.insert(out->values.end(), bytes, bytes + 16);
    }
    // the shader's samplers and the material's textures for them (Dolphin's ShaderAsset
    // "samplers", MaterialAsset "textures"; Resources/MaterialResource.cpp pairs them by index)
    const json samplers = shader.contains("samplers") && shader["samplers"].is_array() ? shader["samplers"] : json::array();
    const json textures = mat.contains("textures") && mat["textures"].is_array() ? mat["textures"] : json::array();
    if (samplers.size() > GraphicsModMaterial::kMaxSamplers)
    {
        why = std::format("its shader '{}' has {} samplers (RecompArch takes {})", shaderName, samplers.size(),
                          GraphicsModMaterial::kMaxSamplers);
        return nullptr;
    }
    for (size_t i = 0; i < samplers.size(); i++)
    {
        const json& sj = samplers[i];
        GraphicsModMaterial::Sampler smp;
        smp.name = Text(sj, "name");
        // its type: Dolphin's AbstractTextureType (0 2D array, 1 2D, 2 cube map)
        const int type = sj.is_object() && sj.contains("type") && sj["type"].is_number() ? sj["type"].get<int>() : -1;
        if (smp.name.empty() || type < 0 || type > 2)
        {
            why = "its shader '" + shaderName + "' has a sampler without a name or of a type RecompArch doesn't know ('" +
                  smp.name + "')";
            return nullptr;
        }
        smp.type = (uint8_t)type;
        // the texture asset's type name for it (TextureAsset.cpp's "type")
        const char* wantType = type == 2 ? "texturecube" : type == 0 ? "texture2darray" : "texture2d";
        const std::string texName = i < textures.size() ? Text(textures[i], "asset") : std::string();
        if (!texName.empty())
        {
            const json* tdata = Asset(m, texName);
            smp.file = tdata ? AssetFile(m, *tdata, "texture") : std::string();
            if (smp.file.empty())
            {
                why = "its texture '" + texName + "' couldn't be read";
                return nullptr;
            }
            // the texture's metadata (optional; DirectFilesystemAssetLibrary::LoadTexture): its
            // type and sampler (TextureAsset.cpp ParseSampler); without it linear and clamped
            const std::string meta = AssetFile(m, *tdata, "metadata");
            // (no metadata: a 2D texture, Dolphin's default; a cube map or array must say so)
            if (meta.empty() && type != 1)
            {
                why = "its texture '" + texName + "' has no metadata saying it is a " + wantType + ", as its shader's samp_" +
                      smp.name + " needs";
                return nullptr;
            }
            if (!meta.empty())
            {
                const json tm = json::parse(meta, nullptr, false, true);
                std::string ttype = Text(tm, "type");
                std::transform(ttype.begin(), ttype.end(), ttype.begin(), [](unsigned char c) { return (char)std::tolower(c); });
                // (the texture's type and the shader's sampler's must agree: a cube map can't be
                // read as a 2D texture or the other way round. Dolphin doesn't check and binds it
                // anyway, which leaves what the shader reads up to the driver)
                if (ttype != wantType)
                {
                    why = "its texture '" + texName + "' is a " + (ttype.empty() ? std::string("(no type)") : ttype) +
                          ", but its shader's samp_" + smp.name + " is a " + wantType;
                    return nullptr;
                }
                auto wrap = [](const json& o, const char* k, uint8_t& out) {
                    std::string v = Text(o, k);
                    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return (char)std::tolower(c); });
                    if (v == "clamp") out = 0;
                    else if (v == "repeat") out = 1;
                    else if (v == "mirror") out = 2;
                    else return false;
                    return true;
                };
                auto filter = [](const json& o, const char* k, bool& linear) {
                    std::string v = Text(o, k);
                    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return (char)std::tolower(c); });
                    if (v != "linear" && v != "near") return false;
                    linear = v == "linear";
                    return true;
                };
                // (Dolphin fails the asset on a value it doesn't know)
                // (only a 2D texture's metadata has a sampler: Dolphin reads none for a cube map or
                // array, ParseSampler only for "texture2d"; they keep linear and clamped here)
                bool ok = true;
                if (type == 1 && tm.contains("wrap_mode"))
                    ok = wrap(tm["wrap_mode"], "u", smp.wrapU) && wrap(tm["wrap_mode"], "v", smp.wrapV);
                if (ok && type == 1 && tm.contains("filter_mode"))
                    ok = filter(tm["filter_mode"], "min", smp.minLinear) && filter(tm["filter_mode"], "mag", smp.magLinear) &&
                         filter(tm["filter_mode"], "mipmap", smp.mipLinear);
                if (!ok)
                {
                    why = "its texture '" + texName + "' has a sampler setting RecompArch doesn't know";
                    return nullptr;
                }
            }
        }
        out->samplers.push_back(std::move(smp));
    }
    const std::string next = mat.contains("next_material_asset") && mat["next_material_asset"].is_string() ? mat["next_material_asset"].get<std::string>() : "";
    if (!next.empty())
    {
        out->next = LoadMaterial(m, next, depth + 1, why);
        if (!out->next) return nullptr;
    }
    return out;
}

std::unique_ptr<Action> MakeAction(const Feature& f, const Mod& m)
{
    auto a = std::make_unique<Action>();
    a->mod = m.title;
    if (f.action == "skip") a->kind = Action::Skip;
    else if (f.action == "print") a->kind = Action::Print;
    else if (f.action == "move" || f.action == "scale")
    {
        a->kind = f.action == "move" ? Action::Move : Action::Scale;
        auto num = [&](const char* k) { return f.data.is_object() && f.data.contains(k) && f.data[k].is_number() ? f.data[k].get<float>() : 0.0f; };
        a->x = num("X");
        a->y = num("Y");
        a->z = num("Z");
    }
    else if (f.action == "custom_pipeline")
    {
        // (Dolphin's CustomPipelineAction: its material runs after the EFB copies of the group)
        a->kind = Action::CustomPipeline;
        const std::string name = Text(f.data, "material_asset");
        std::string why;
        a->material = name.empty() ? nullptr : LoadMaterial(m, name, 0, why);
        if (!a->material)
        {
            LOG_WARN("graphics mod '{}': its custom_pipeline can't run: {}", m.title, name.empty() ? "no material_asset" : why);
            return nullptr;
        }
    }
    else return nullptr;
    return a;
}

// ---- the loaded state (GX thread) ----

struct FBKey
{
    uint32_t w, h, fmt;
    bool operator<(const FBKey& o) const { return std::tie(w, h, fmt) < std::tie(o.w, o.h, o.fmt); }
};
std::vector<std::unique_ptr<Action>> s_actions;
std::unordered_map<std::string, std::vector<Action*>> s_drawStarted, s_loadTexture, s_projTexture;
std::vector<Action*> s_projection[2];   // [0] 3d, [1] 2d
std::map<FBKey, std::vector<Action*>> s_efb;
bool s_wantNames = false;
fs::file_time_type s_profileTime{};
bool s_loadedOn = false;
int s_printed = 0;   // (the print action's lines, at most kMaxPrinted)
constexpr int kMaxPrinted = 500;

void Print(const Action& a, const std::string& what)
{
    if (s_printed >= kMaxPrinted) return;
    if (++s_printed == kMaxPrinted) LOG_INFO("graphics mod print: (no more lines)");
    else LOG_INFO("graphics mod print ({}): {}", a.mod, what);
}

fs::file_time_type ProfileTime(const fs::path& gameFolder)
{
    std::error_code ec;
    fs::file_time_type t = fs::last_write_time(ProfilePath(gameFolder), ec);
    return ec ? fs::file_time_type{} : t;
}
}   // namespace

fs::path GraphicsMods_UserDir(const fs::path& gameFolder) { return gameFolder / "graphic_mods"; }

std::vector<GraphicsModInfo> GraphicsMods_List(const std::string& gameId, const fs::path& gameFolder)
{
    std::vector<GraphicsModInfo> out;
    std::vector<Mod> mods = LoadMods(gameId, gameFolder);
    // the groups this game's mods name (as GraphicsMods_Load finds a feature's group)
    std::set<std::string> groups;
    for (const Mod& m : mods)
        for (const auto& g : m.groups)
        {
            groups.insert(g.first);
            groups.insert(m.title + "." + g.first);
        }
    for (const Mod& m : mods)
    {
        GraphicsModInfo i{ m.source, m.path, m.title, m.author, m.description, m.enabled, "" };
        bool any = false;
        for (const Feature& f : m.features)
        {
            if (const char* why = Unsupported(f.action)) i.unsupported = why;
            any |= groups.count(m.title + "." + f.group) || groups.count(f.group);
        }
        i.nothingToDo = !any;
        out.push_back(std::move(i));
    }
    return out;
}

bool GraphicsMods_SetEnabled(const std::string& gameId, const fs::path& gameFolder, const std::string& source,
                             const std::string& path, bool enabled)
{
    (void)gameId;
    json profile = ReadProfile(gameFolder);
    if (!profile.contains("mods") || !profile["mods"].is_array()) profile["mods"] = json::array();
    bool found = false;
    for (json& p : profile["mods"])
        if (Text(p, "source") == source && Text(p, "path") == path)
        {
            p["enabled"] = enabled;
            found = true;
        }
    if (!found) profile["mods"].push_back({ { "source", source }, { "path", path }, { "enabled", enabled }, { "weight", 0 } });
    std::error_code ec;
    fs::create_directories(gameFolder, ec);
    fs::path tmp = ProfilePath(gameFolder);
    tmp += ".tmp";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!(o << profile.dump(4))) return false;
    }
    fs::rename(tmp, ProfilePath(gameFolder), ec);
    return !ec;
}

void GraphicsMods_Load(bool on)
{
    s_actions.clear();
    s_drawStarted.clear();
    s_loadTexture.clear();
    s_projTexture.clear();
    s_projection[0].clear();
    s_projection[1].clear();
    s_efb.clear();
    s_wantNames = false;
    s_loadedOn = on;
    s_printed = 0;
    // (no game: a FIFO recording playing, gx/fifo_record.h)
    if (!Region_Selected()) return;
    const fs::path folder = GameFolder_Current();
    s_profileTime = ProfileTime(folder);
    if (!on) return;
    const std::string gameId = Region_Current().gameId;
    std::vector<Mod> mods = LoadMods(gameId, folder);
    // every group by name and by "<mod title>.<name>" (a feature prefers its own mod's), from
    // every mod of the game, on or off: the "All Games" mods act on the game mods' groups
    std::map<std::string, std::vector<Target>> groups;
    for (const Mod& m : mods)
        for (const auto& [name, targets] : m.groups)
        {
            auto& g = groups[name];
            g.insert(g.end(), targets.begin(), targets.end());
            auto& own = groups[m.title + "." + name];
            own.insert(own.end(), targets.begin(), targets.end());
        }
    int on_ = 0;
    for (const Mod& m : mods)
    {
        if (!m.enabled) continue;   // (Dolphin's DecoratedAction: a mod that's off does nothing)
        on_++;
        for (const Feature& f : m.features)
        {
            auto it = groups.find(m.title + "." + f.group);
            if (it == groups.end()) it = groups.find(f.group);
            if (it == groups.end())
            {
                LOG_WARN("graphics mod '{}': its group '{}' isn't in any of this game's mods", m.title, f.group);
                continue;
            }
            std::unique_ptr<Action> a = MakeAction(f, m);
            if (!a)
            {
                // (null for an action that is known but can't run: MakeAction has said why. Formatting the
                // null pointer crashed the game as it started)
                const char* why = Unsupported(f.action);
                LOG_WARN("graphics mod '{}': action '{}' left out ({})", m.title, f.action, why ? why : "see above");
                continue;
            }
            for (const Target& t : it->second)
                switch (t.kind)
                {
                    case TargetKind::DrawStarted: s_drawStarted[t.texture].push_back(a.get()); break;
                    case TargetKind::LoadTexture: s_loadTexture[t.texture].push_back(a.get()); break;
                    case TargetKind::CreateTexture: break;   // (only Dolphin's custom_pipeline uses these)
                    case TargetKind::EFB: s_efb[{ t.width, t.height, t.format }].push_back(a.get()); break;
                    case TargetKind::XFB: break;   // (no action does anything with an XFB copy)
                    case TargetKind::Projection:
                        if (t.hasTexture) s_projTexture[t.texture + (t.orthographic ? "_1" : "_0")].push_back(a.get());
                        else s_projection[t.orthographic ? 1 : 0].push_back(a.get());
                        break;
                }
            s_actions.push_back(std::move(a));
        }
    }
    s_wantNames = !s_drawStarted.empty() || !s_loadTexture.empty() || !s_projTexture.empty();
    LOG_INFO("graphics mods: {} of {} on for {} ({} actions)", on_, mods.size(), gameId, s_actions.size());
}

bool GraphicsMods_Changed(bool on)
{
    if (on != s_loadedOn) return true;
    if (!Region_Selected()) return false;
    return ProfileTime(GameFolder_Current()) != s_profileTime;
}

bool GraphicsMods_WantTextureNames() { return s_wantNames; }

void GraphicsMods_TextureLoaded(const std::string& name)
{
    auto it = s_loadTexture.find(name);
    if (it == s_loadTexture.end()) return;
    for (Action* a : it->second)
        if (a->kind == Action::Print) Print(*a, "texture loaded: " + name);
}

bool GraphicsMods_SkipDraw(const std::string* const* names, int count)
{
    if (s_drawStarted.empty()) return false;
    bool skip = false;
    for (int i = 0; i < count; i++)
    {
        if (!names[i] || names[i]->empty()) continue;
        auto it = s_drawStarted.find(*names[i]);
        if (it == s_drawStarted.end()) continue;
        for (Action* a : it->second)
        {
            if (a->kind == Action::Skip) skip = true;
            else if (a->kind == Action::Print) Print(*a, "draw started with " + *names[i]);
        }
    }
    return skip;
}

void GraphicsMods_Projection(bool orthographic, const std::string* const* names, int count, float proj[4][4])
{
    if (s_projection[0].empty() && s_projection[1].empty() && s_projTexture.empty()) return;
    std::vector<Action*> actions = s_projection[orthographic ? 1 : 0];
    if (!s_projTexture.empty())
        for (int i = 0; i < count; i++)
            if (names[i] && !names[i]->empty())
                if (auto it = s_projTexture.find(*names[i] + (orthographic ? "_1" : "_0")); it != s_projTexture.end())
                    actions.insert(actions.end(), it->second.begin(), it->second.end());
    for (Action* a : actions)
        switch (a->kind)
        {
            case Action::Move:
            {
                // matrix * Translate(offset): the offset moved through the matrix into its last column
                const float t[3] = { a->x, a->y, a->z };
                for (int r = 0; r < 4; r++) proj[r][3] += proj[r][0] * t[0] + proj[r][1] * t[1] + proj[r][2] * t[2];
                break;
            }
            case Action::Scale:
                // (Dolphin: data[0] and data[5], the x and y scales)
                proj[0][0] *= a->x;
                proj[1][1] *= a->y;
                break;
            case Action::Print: Print(*a, orthographic ? "2d projection" : "3d projection"); break;
            case Action::Skip: case Action::CustomPipeline: break;
        }
}

bool GraphicsMods_BeforeEFB(uint32_t width, uint32_t height, uint32_t format, uint32_t& scaledW, uint32_t& scaledH)
{
    if (s_efb.empty()) return false;
    auto it = s_efb.find({ width, height, format });
    if (it == s_efb.end()) return false;
    bool skip = false;
    for (Action* a : it->second)
        switch (a->kind)
        {
            case Action::Skip: skip = true; break;
            case Action::Scale:
                // (as Dolphin's ScaleAction::BeforeEFB: relative to the copy's own size, so 1 is
                // the console's resolution whatever the internal one; at most the biggest texture
                // graphics cards make)
                if (a->x > 0) scaledW = (uint32_t)std::min((float)width * a->x, 16384.0f);
                if (a->y > 0) scaledH = (uint32_t)std::min((float)height * a->y, 16384.0f);
                break;
            case Action::Print:
                Print(*a, std::format("EFB copy {}x{} format {}, made at {}x{}", width, height, format, scaledW, scaledH));
                break;
            case Action::Move: case Action::CustomPipeline: break;
        }
    return skip;
}

const std::vector<const GraphicsModMaterial*>& GraphicsMods_AfterEFB(uint32_t width, uint32_t height, uint32_t format)
{
    static std::vector<const GraphicsModMaterial*> out;
    out.clear();
    if (s_efb.empty()) return out;
    auto it = s_efb.find({ width, height, format });
    if (it == s_efb.end()) return out;
    for (Action* a : it->second)
        if (a->kind == Action::CustomPipeline && a->material) out.push_back(a->material.get());
    return out;
}
