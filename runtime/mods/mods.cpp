// SPDX-License-Identifier: GPL-2.0-only
#include "mods.h"
#include "../game.h"
#include "../install/releases.h"
#include "../log.h"
#include "../game_folder.h"
#include "../platform/platform.h"
#include "patch_apply.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <set>

namespace fs = std::filesystem;

namespace
{
std::vector<ModInfo> s_loaded;
std::string s_dirOverride;
fs::path s_cacheDir;   // patched files (Mods_SetCacheDir)

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

std::string Trim(std::string s)
{
    auto ws = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && ws(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && ws(s[i])) i++;
    return s.substr(i);
}

std::string Utf8(const fs::path& p)
{
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

// mod.ini: "key = value" lines in any section. Storybook Mod Manager writes [Mod] with
// Name/Author/Version; title and description are accepted as well.
void ReadIni(const fs::path& path, ModInfo& m)
{
    std::ifstream f(path);
    std::string line;
    bool first = true;
    while (std::getline(f, line))
    {
        if (first && line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB &&
            (unsigned char)line[2] == 0xBF)
            line = line.substr(3);
        first = false;
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Lower(Trim(line.substr(0, eq)));
        std::string val = Trim(line.substr(eq + 1));
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') val = val.substr(1, val.size() - 2);
        if (val.empty()) continue;
        if (key == "title" || key == "name") m.title = val;
        else if (key == "author") m.author = val;
        else if (key == "version") m.version = val;
        else if (key == "description") m.description = val;
        else if (key == "releases")
        {
            // game IDs or region names, separated by commas or spaces
            std::string id;
            for (char c : val + ",")
                if (c == ',' || c == ' ' || c == ';')
                {
                    if (!id.empty()) m.releases.push_back(id);
                    id.clear();
                }
                else
                    id += (char)toupper((unsigned char)c);
        }
    }
}

bool ReleaseMatches(const std::vector<std::string>& releases, const std::string& gameId)
{
    if (releases.empty() || gameId.empty()) return true;
    // region names -> game IDs, from the installed release's game (recipes/<console>/<game>/mod_regions.inc)
    const GameRelease* rel = Release_Find(gameId);
    for (auto& r : releases)
    {
        if (r == gameId) return true;
        if (!rel) continue;
        for (size_t k = 0; k < rel->gameInfo->modRegionCount; k++)
            if (r == rel->gameInfo->modRegions[k].first && gameId == rel->gameInfo->modRegions[k].second) return true;
    }
    return false;
}

// Where the mirror of files/ starts: <mod>/files if there is one, else the mod folder.
// A folder holding just one folder that has a mod.ini or files/ (an archive extracted
// with an extra level) is looked through.
fs::path ContentRoot(const fs::path& dir)
{
    std::error_code ec;
    fs::path d = dir;
    for (int depth = 0; depth < 3; depth++)
    {
        if (fs::is_directory(d / "files", ec)) return d / "files";
        if (fs::exists(d / "mod.ini", ec)) return d;
        fs::path only;
        int dirs = 0, files = 0;
        for (auto& e : fs::directory_iterator(d, ec))
        {
            if (e.is_directory(ec)) { dirs++; only = e.path(); }
            else files++;
        }
        if (dirs == 1 && files == 0 &&
            (fs::is_directory(only / "files", ec) || fs::exists(only / "mod.ini", ec)))
        {
            d = only;
            continue;
        }
        return d;
    }
    return d;
}

// files under root, relative and '/'-separated
std::vector<std::pair<std::string, fs::path>> ListFiles(const fs::path& root)
{
    std::vector<std::pair<std::string, fs::path>> out;
    std::error_code ec;
    fs::path longRoot = Mods_LongPath(root);
    for (auto it = fs::recursive_directory_iterator(longRoot, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        if (ec) break;
        if (!it->is_regular_file(ec)) continue;
        std::string rel = Utf8(it->path().lexically_relative(longRoot));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        out.push_back({ rel, it->path() });
    }
    std::sort(out.begin(), out.end());
    return out;
}

// files a mod may carry besides game files (not reported as unknown)
bool IsModMetadata(const std::string& rel)
{
    std::string l = Lower(rel);
    size_t slash = l.rfind('/');
    std::string name = slash == std::string::npos ? l : l.substr(slash + 1);
    std::string ext = name.find('.') == std::string::npos ? "" : name.substr(name.rfind('.'));
    // a code mod's parts (code_mods.h) aren't game files either: they go into the build
    bool code = l.rfind("hooks/", 0) == 0 || l.rfind("gecko/", 0) == 0 || l.rfind("patches/", 0) == 0 ||
                Patch_FormatOf(name) != PatchFormat::None || ext == ".gct" || l == "main.dol" || l == "sys/main.dol";
    return code || name == "mod.ini" || name == "packed_files.bin" || ext == ".json" || ext == ".md" || ext == ".png" ||
           ext == ".jpg" || ext == ".jpeg" || ext == ".gif" || ext == ".webp" || name.rfind("readme", 0) == 0;
}

bool ReadAll(const fs::path& p, std::vector<uint8_t>& out)
{
    std::ifstream f(Mods_LongPath(p), std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// FNV-1a 64 over a file's path, size and modification time: what a patched file was made
// from, so the cache never hands out a result of older inputs
uint64_t InputsHash(uint64_t h, const fs::path& p)
{
    std::error_code ec;
    std::string s = Utf8(p) + "|" + std::to_string(fs::file_size(p, ec)) + "|" +
                    std::to_string((long long)fs::last_write_time(p, ec).time_since_epoch().count()) + ";";   // (libc++: a 128-bit count)
    for (unsigned char c : s) h = (h ^ c) * 0x100000001B3ull;
    return h;
}

struct FilePatch
{
    size_t mod;
    fs::path host;
    std::string rel;   // as named in the mod
};

// Applies the patches for one disc file to the file the game would otherwise read (base)
// and writes the result to the cache; false (and the overlay keeps base) if none applied.
bool PatchFile(const std::vector<ModInfo>& mods, const std::string& discPath, const fs::path& base,
               const std::vector<FilePatch>& patches, ModOverride& out)
{
    uint64_t key = InputsHash(0xCBF29CE484222325ull, base);
    for (auto& p : patches) key = InputsHash(key, p.host);
    fs::path dir = s_cacheDir.empty() ? fs::temp_directory_path() / "recomparch_mod_cache" : s_cacheDir;
    std::string leaf = discPath.substr(discPath.rfind('/') + 1);
    fs::path cached = dir / std::format("{:016x}_{}", key, leaf);
    std::error_code ec;
    if (fs::exists(cached, ec))   // made before from the same inputs
    {
        out = { cached, fs::file_size(cached, ec), patches.front().mod };
        LOG_INFO("mods: {} patched by {} patch(es) (cached)", discPath, patches.size());
        return true;
    }
    std::vector<uint8_t> data, patch, next;
    if (!ReadAll(base, data))
    {
        LOG_WARN("mods: cannot read {} to patch it", Utf8(base));
        return false;
    }
    int applied = 0;
    for (auto& p : patches)
    {
        std::string err;
        if (!ReadAll(p.host, patch) || !Patch_Apply(Patch_FormatOf(p.rel), patch, data, next, err))
        {
            LOG_WARN("mods: {}: {} not applied: {}", mods[p.mod].title, p.rel, err.empty() ? "cannot read it" : err);
            continue;
        }
        data.swap(next);
        applied++;
        LOG_INFO("mods: {} patches {} ({})", mods[p.mod].title, discPath, p.rel);
    }
    if (!applied || data.size() > 0xFFFFFFFFull) return false;
    fs::create_directories(dir, ec);
    // written under another name first, so a run stopped halfway never leaves a file the
    // next run would take as finished
    fs::path part = cached;
    part += ".part";
    {
        std::ofstream f(Mods_LongPath(part), std::ios::binary);
        f.write((const char*)data.data(), (std::streamsize)data.size());
        if (!f)
        {
            LOG_WARN("mods: cannot write the patched {} to {}", discPath, Utf8(dir));
            return false;
        }
    }
    fs::rename(Mods_LongPath(part), Mods_LongPath(cached), ec);
    if (ec)
    {
        LOG_WARN("mods: cannot write the patched {} to {}", discPath, Utf8(dir));
        return false;
    }
    out = { cached, data.size(), patches.front().mod };
    return true;
}

}   // namespace

void Mods_SetCacheDir(const fs::path& dir) { s_cacheDir = dir; }

void Mods_SetDirOverride(const std::string& dir) { s_dirOverride = dir; }

std::vector<fs::path> Mods_Roots(const std::string& configuredDir)
{
    if (!s_dirOverride.empty()) return { fs::path(s_dirOverride) };
    if (!configuredDir.empty()) return { fs::path(configuredDir) };
    fs::path exe = Platform_UserDir();   // the exe directory on Windows
    std::vector<fs::path> roots = { exe / "mods", exe / "game" / "mods", exe / ".." / "game" / "mods" };
    // the hub: the game's own folder first (games/<game>/mods, where new mods go); the shared
    // folders still count (mods are per release anyway)
    if (GameFolder_PerGame() && Game_Current()) roots.insert(roots.begin(), GameFolder_Current() / "mods");
    return roots;
}

fs::path Mods_MainDir(const std::string& configuredDir)
{
    std::error_code ec;
    if (GameFolder_PerGame() && Game_Current() && configuredDir.empty() && s_dirOverride.empty())
        return GameFolder_Current() / "mods";
    for (auto& r : Mods_Roots(configuredDir))
        if (fs::is_directory(r, ec)) return fs::weakly_canonical(r, ec);
    return Mods_Roots(configuredDir).front();
}

std::vector<ModInfo> Mods_Scan(const std::vector<fs::path>& roots, const std::vector<ModSetting>& settings,
                               const std::string& gameId)
{
    std::vector<ModInfo> found;
    std::set<std::string> seen;   // folder names, lower case: the first root wins
    std::error_code ec;
    for (auto& root : roots)
    {
        if (!fs::is_directory(root, ec)) continue;
        std::vector<fs::path> dirs;
        for (auto& e : fs::directory_iterator(root, ec))
            if (e.is_directory(ec)) dirs.push_back(e.path());
        std::sort(dirs.begin(), dirs.end());
        for (auto& d : dirs)
        {
            ModInfo m;
            m.folder = Utf8(d.filename());
            if (m.folder.empty() || m.folder[0] == '.' || !seen.insert(Lower(m.folder)).second) continue;
            m.dir = d;
            m.root = ContentRoot(d);
            for (fs::path ini : { d / "mod.ini", m.root / "mod.ini", m.root.parent_path() / "mod.ini" })
                if (fs::exists(ini, ec))
                {
                    ReadIni(ini, m);
                    break;
                }
            if (m.title.empty()) m.title = m.folder;
            m.forRelease = ReleaseMatches(m.releases, gameId);
            m.fileCount = ListFiles(m.root).size();
            found.push_back(std::move(m));
        }
    }
    // load order: the configured mods first, then the new ones (already sorted by name)
    std::vector<ModInfo> mods;
    std::vector<bool> used(found.size());
    for (auto& s : settings)
        for (size_t i = 0; i < found.size(); i++)
            if (!used[i] && Lower(found[i].folder) == Lower(s.folder))
            {
                used[i] = true;
                found[i].enabled = s.enabled;
                mods.push_back(found[i]);
                break;
            }
    for (size_t i = 0; i < found.size(); i++)
        if (!used[i]) mods.push_back(found[i]);
    return mods;
}

std::vector<ModSetting> Mods_Settings(const std::vector<ModInfo>& mods)
{
    std::vector<ModSetting> s;
    for (auto& m : mods) s.push_back({ m.folder, m.enabled });
    return s;
}

std::map<std::string, ModOverride> Mods_BuildOverlay(const std::vector<ModInfo>& mods,
                                                     const std::vector<std::string>& discFiles,
                                                     const fs::path& discFilesDir)
{
    // disc paths by lower case (Windows file names and the mods' are case-insensitive)
    std::map<std::string, std::string> disc;
    for (auto& f : discFiles) disc.emplace(Lower(f), f);

    std::map<std::string, ModOverride> result;
    std::map<std::string, std::vector<size_t>> claimed;   // disc path -> mods that have it
    std::map<std::string, std::vector<FilePatch>> patches;   // disc path -> patches for it, load order
    for (size_t i = 0; i < mods.size(); i++)
    {
        const ModInfo& m = mods[i];
        if (!m.enabled) continue;
        if (!m.forRelease)
        {
            LOG_INFO("mods: {} is not for this release (mod.ini releases), not loaded", m.title);
            continue;
        }
        int replaced = 0, patched = 0;
        std::vector<std::string> unknown;
        std::vector<std::pair<std::string, fs::path>> modFiles = ListFiles(m.root);
        // a mod laid out as <mod>/files/...: its patches/ folder sits next to files/
        std::error_code pec;
        if (m.root != m.dir && fs::is_directory(m.dir / "patches", pec))
            for (auto& [rel, host] : ListFiles(m.dir / "patches")) modFiles.push_back({ "patches/" + rel, host });
        for (auto& [rel, host] : modFiles)
        {
            auto d = disc.find(Lower(rel));
            if (d == disc.end())
            {
                // a patch named after a disc file (<file>.bps, ...), here or under patches/
                std::string target = Patch_TargetName(rel);
                if (Lower(target).rfind("patches/", 0) == 0) target = target.substr(8);
                auto t = target.empty() ? disc.end() : disc.find(Lower(target));
                if (t != disc.end())
                {
                    patches[t->second].push_back({ i, host, rel });
                    patched++;
                }
                else if (!IsModMetadata(rel))
                    unknown.push_back(rel);
                continue;
            }
            std::error_code ec;
            uint64_t size = fs::file_size(host, ec);
            if (ec || size > 0xFFFFFFFFull)
            {
                LOG_WARN("mods: {}: cannot use {}", m.title, Utf8(host));
                continue;
            }
            replaced++;
            claimed[d->second].push_back(i);
            if (result.emplace(d->second, ModOverride{ host, size, i }).second)
                LOG_INFO("mods: {} replaces {} ({} bytes)", m.title, d->second, size);
        }
        if (patched) LOG_INFO("mods: {} ({}) loaded: {} game files, {} patches", m.title, Utf8(m.root), replaced, patched);
        else LOG_INFO("mods: {} ({}) loaded: {} game files", m.title, Utf8(m.root), replaced);
        if (!unknown.empty())
        {
            std::string list;
            for (size_t k = 0; k < unknown.size() && k < 5; k++) list += (k ? ", " : "") + unknown[k];
            if (unknown.size() > 5) list += ", ...";
            LOG_INFO("mods: {}: {} files are not game files (ignored): {}", m.title, unknown.size(), list);
        }
    }
    for (auto& [path, who] : claimed)
        if (who.size() > 1)
        {
            std::string others;
            for (size_t k = 1; k < who.size(); k++) others += (k > 1 ? ", " : "") + mods[who[k]].title;
            LOG_WARN("mods: {} is replaced by more than one mod; {} wins (load order) over {}", path,
                     mods[who[0]].title, others);
        }
    // patches: onto the file the game would get otherwise (a replacing mod's or the install's)
    for (auto& [path, list] : patches)
    {
        auto r = result.find(path);
        fs::path base = r != result.end() ? r->second.host : discFilesDir / fs::path(std::u8string(path.begin(), path.end()));
        if (r == result.end() && discFilesDir.empty())
        {
            LOG_WARN("mods: {} has patches but the installed file isn't known here; not patched", path);
            continue;
        }
        ModOverride o;
        if (PatchFile(mods, path, base, list, o)) result[path] = o;
    }
    // the cache is the program's own: patched files no mod makes any more (made from an
    // older patch or file, or by a mod now turned off) are removed
    if (!s_cacheDir.empty())
    {
        std::set<fs::path> used;
        for (auto& [path, o] : result) used.insert(o.host.filename());
        std::error_code ec;
        for (auto& e : fs::directory_iterator(s_cacheDir, ec))
            if (e.is_regular_file(ec) && !used.count(e.path().filename())) fs::remove(e.path(), ec);
    }
    return result;
}

fs::path Mods_LongPath(const fs::path& p)
{
#ifndef _WIN32
    return p;   // no MAX_PATH limit
#else
    const std::wstring prefix = LR"(\\?\)";
    if (p.native().rfind(prefix, 0) == 0) return p;
    std::error_code ec;
    fs::path abs = fs::absolute(p, ec).lexically_normal();
    abs.make_preferred();
    const std::wstring& w = abs.native();
    if (w.rfind(LR"(\\)", 0) == 0) return fs::path(prefix + L"UNC\\" + w.substr(2));   // \\server\share
    return fs::path(prefix + w);
#endif
}

void Mods_SetLoaded(std::vector<ModInfo> mods) { s_loaded = std::move(mods); }
const std::vector<ModInfo>& Mods_Loaded() { return s_loaded; }
