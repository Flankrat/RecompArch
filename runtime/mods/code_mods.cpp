// SPDX-License-Identifier: GPL-3.0-or-later
// Code parts of a mod and whether the program was built with them (see code_mods.h; the
// same rules as tools/code_mods.py, which the build uses).
#include "code_mods.h"
#include "mods.h"
#include "patch_apply.h"
#include "../config.h"
#include "../cpu/ppc_context.h"
#include "../platform/sha1.h"
#include "../region.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
// Copy with A-Z mapped to a-z, other bytes as they are
std::string Lower(std::string text)
{
    for (char& character : text)
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character + ('a' - 'A'));
    return text;
}

// UTF-8 text of a path with '/' between components
std::string Utf8(const fs::path& p)
{
    const std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

// Every byte of a file; empty when it cannot be opened or isn't one (mod.json can name a folder)
std::vector<uint8_t> ReadAll(const fs::path& p)
{
    std::vector<uint8_t> fileBytes;
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return fileBytes;   // (a folder opens as a file on Linux, and reading it throws)
    std::ifstream fileStream(p, std::ios::binary);
    if (fileStream) fileBytes.assign(std::istreambuf_iterator<char>(fileStream), std::istreambuf_iterator<char>());
    return fileBytes;
}

bool In(const std::string& s, std::initializer_list<const char*> list)
{
    for (const char* x : list)
        if (s == x) return true;
    return false;
}

bool EndsWith(const std::string& s, const char* e)
{
    size_t n = strlen(e);
    return s.size() >= n && s.compare(s.size() - n, n, e) == 0;
}

// Whether a path mod.json names stays inside the mod's folder (tools/code_mods.py's inside_mod, the
// same rule): no drive, no leading separator, no ".."
bool InsideMod(const std::string& rel)
{
    if (rel.empty() || rel.find(':') != std::string::npos || rel.find('\0') != std::string::npos) return false;
    if (rel.front() == '/' || rel.front() == '\\') return false;
    for (size_t start = 0; start <= rel.size();)
    {
        size_t end = rel.find_first_of("/\\", start);
        if (end == std::string::npos) end = rel.size();
        if (rel.compare(start, end - start, "..") == 0) return false;
        start = end + 1;
    }
    return true;
}

// What a patch in a mod is for (tools/code_mods.py's patch_kind, the same rules): main.dol
// (named main.dol.<ext>, or an unnamed .bps/.ups at the top or in patches/), a module
// (named after a .rel/.rso), another file (applied when the game loads it), or nothing
enum class PatchFor { None, Dol, Module, Asset };
PatchFor PatchKind(const std::string& rel)
{
    std::string low = Lower(rel);
    PatchFormat f = Patch_FormatOf(low);
    if (f == PatchFormat::None) return PatchFor::None;
    std::string target = Patch_TargetName(low);
    for (const char* prefix : { "files/", "patches/" })
        if (target.rfind(prefix, 0) == 0) target = target.substr(strlen(prefix));
    std::string last = target.substr(target.rfind('/') == std::string::npos ? 0 : target.rfind('/') + 1);
    if (last == "main.dol") return PatchFor::Dol;
    if (EndsWith(last, ".rel") || EndsWith(last, ".rso")) return PatchFor::Module;
    size_t dot = last.rfind('.');
    std::string ext = dot == std::string::npos ? "" : last.substr(dot + 1);
    bool alnum = !ext.empty() && ext.size() <= 5 &&
                 std::all_of(ext.begin(), ext.end(), [](unsigned char c) { return std::isalnum(c); });
    bool digits = std::all_of(ext.begin(), ext.end(), [](unsigned char c) { return std::isdigit(c); });
    if (alnum && !digits) return PatchFor::Asset;
    std::string folder = low.rfind('/') == std::string::npos ? "" : low.substr(0, low.rfind('/'));
    if ((f == PatchFormat::Bps || f == PatchFormat::Ups) && (folder.empty() || folder == "patches")) return PatchFor::Dol;
    return PatchFor::None;
}
}   // namespace

CodeModInfo CodeMods_Scan(const fs::path& modDir)
{
    CodeModInfo info;
    std::set<std::string> named;   // code parts: paths inside the mod, '/'-separated
    auto add = [&](const std::string& rel, const std::string& what) {
        if (!InsideMod(rel))   // (only mod.json can name such a path: the build refuses the mod)
        {
            info.unsupported.push_back(rel);
            return;
        }
        if (named.insert(rel).second) info.parts.push_back(what + " " + rel);
    };

    // mod.json's "code" names the parts itself
    bool manifest = false;
    std::error_code ec;
    if (fs::exists(modDir / "mod.json", ec))
    {
        try
        {
            std::vector<uint8_t> j = ReadAll(modDir / "mod.json");
            auto m = nlohmann::json::parse(j.begin(), j.end());
            if (m.contains("code") && m["code"].is_object())
            {
                manifest = true;
                const auto& c = m["code"];
                if (c.contains("dol") && c["dol"].is_string()) add(c["dol"].get<std::string>(), "replaces main.dol:");
                for (const char* key : { "patches", "gecko", "hooks", "modules" })
                    if (c.contains(key) && c[key].is_array())
                        for (auto& v : c[key])
                            if (v.is_string())
                                add(v.get<std::string>(), !strcmp(key, "patches") ? "patch" :
                                                         !strcmp(key, "gecko") ? "Gecko codes" :
                                                         !strcmp(key, "modules") ? "module" : "C++ hooks");
            }
        }
        catch (...) {}   // a broken mod.json: the folder's layout decides
    }

    for (auto it = fs::recursive_directory_iterator(modDir, ec); it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        if (ec || !it->is_regular_file(ec)) continue;
        fs::path relPath = it->path().lexically_relative(modDir);
        std::string rel = Utf8(relPath);
        std::string dir = Utf8(relPath.parent_path());           // "" at the top
        std::string low = Lower(Utf8(relPath.filename()));
        std::string ext = Lower(Utf8(relPath.extension()));
        // the mod's own description, read-me and pictures aren't game files
        bool about = dir.empty() && (low == "mod.ini" || low == "mod.json" ||
                                     In(ext, { ".txt", ".md", ".pdf", ".png", ".jpg", ".jpeg", ".url" }));
        if (manifest)
        {
            if (!named.count(rel) && !about) info.assets = true;
            continue;
        }
        if (low == "main.dol" && (dir.empty() || dir == "sys")) add(rel, "replaces main.dol:");
        else if (Patch_FormatOf(low) != PatchFormat::None || ext == ".ppf")
        {
            switch (PatchKind(rel))
            {
            case PatchFor::Dol: add(rel, "patch"); break;
            case PatchFor::Module: add(rel, "module patch"); break;
            case PatchFor::Asset: info.assets = true; break;   // applied when the game loads the file
            default: info.unsupported.push_back(rel); break;
            }
        }
        else if (ext == ".rel" || ext == ".rso")
            add(rel, "replaces module:");   // the game loads it like any file; the build recompiles it
        else if ((dir == "gecko" && In(ext, { ".gct", ".txt", ".ini" })) || (dir.empty() && ext == ".gct"))
            add(rel, "Gecko codes");
        else if (dir == "hooks" && ext == ".cpp")
            add(rel, "C++ hooks");
        else if (!about)
            info.assets = true;
    }

    if (!named.empty())
    {
        // std::set sorts the paths bytewise, like the build's sorted() of UTF-8 bytes
        Sha1 h;
        for (const std::string& rel : named)
        {
            h.Update(rel.data(), rel.size());
            h.Update("", 1);
            std::vector<uint8_t> d = ReadAll(modDir / fs::path(std::u8string(rel.begin(), rel.end())));
            if (!d.empty()) h.Update(d.data(), d.size());
        }
        uint8_t out[20];
        h.Final(out);
        for (uint8_t b : out) info.fingerprint += std::format("{:02x}", b);
    }
    return info;
}

std::vector<fs::path> CodeMods_EnabledDirs(const std::string& releaseId)
{
    std::vector<fs::path> dirs;
    for (const ModInfo& m : Mods_Scan(Mods_Roots(g_config.modsDir), g_config.mods, releaseId))
        if (m.enabled && m.forRelease && CodeMods_Scan(m.dir).HasCode()) dirs.push_back(m.dir);
    return dirs;
}

std::string CodeMods_ProfileIdOf(const std::vector<std::pair<std::string, std::string>>& folderFingerprints)
{
    if (folderFingerprints.empty()) return "";
    // FNV-1a 64 over "folder=fingerprint\n" per mod, in load order (the build's codeMods lines)
    uint64_t h = 0xcbf29ce484222325ull;
    for (const auto& [folder, fingerprint] : folderFingerprints)
        for (char c : folder + "=" + fingerprint + "\n")
        {
            h ^= (uint8_t)c;
            h *= 0x100000001b3ull;
        }
    return std::format("{:012x}", h >> 16);
}

std::string CodeMods_ProfileId(const std::vector<fs::path>& modDirs)
{
    std::vector<std::pair<std::string, std::string>> parts;
    for (const fs::path& d : modDirs) parts.push_back({ Utf8(d.filename()), CodeMods_Scan(d).fingerprint });
    return CodeMods_ProfileIdOf(parts);
}

CodeModBuild CodeMods_BuildState(const std::string& folder, const CodeModInfo& info)
{
    if (!info.HasCode()) return CodeModBuild::NotNeeded;
    if (!Region_Selected()) return CodeModBuild::Missing;
    const char* built = Region_Code().codeMods;
    std::istringstream in(built ? built : "");
    std::string line;
    bool known = false;
    while (std::getline(in, line))
    {
        size_t eq = line.rfind('=');
        if (eq == std::string::npos || line.substr(0, eq) != folder) continue;
        known = true;
        if (line.substr(eq + 1) == info.fingerprint) return CodeModBuild::BuiltIn;
    }
    return known ? CodeModBuild::Outdated : CodeModBuild::Missing;
}
