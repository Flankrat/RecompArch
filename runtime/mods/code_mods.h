// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Which parts of a mod change the game's code, and whether the running program was built
// with the mod as it is now. The rules are tools/code_mods.py's (the build's): a
// replacement main.dol (main.dol, sys/main.dol), patches for it (main.dol.<bps|ups|ips|
// xdelta|vcdiff>, or an unnamed .bps/.ups at the top or in patches/), code modules the game
// links at run time (.rel/.rso replacements, or patches named after one), Gecko codes
// (gecko/*, *.gct at the top), C++ hooks (hooks/*.cpp), or what mod.json's "code" names.
// Patches named after other game files aren't code: the program applies them itself
// (mods.h). The fingerprint is the build's too: SHA-1 over each code part's path inside
// the mod ('/'-separated, sorted) and content.
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

struct CodeModInfo
{
    std::vector<std::string> parts;     // e.g. "patch main.dol.bps", "C++ hooks hooks/a.cpp"
    std::vector<std::string> unsupported;   // patch files the build can't use yet
    bool assets = false;                // also has replacement game files
    std::string fingerprint;            // hex SHA-1, empty without code parts
    bool HasCode() const { return !parts.empty(); }
    // "asset", "code" or "hybrid"
    const char* Kind() const { return parts.empty() ? "asset" : assets ? "hybrid" : "code"; }
};

CodeModInfo CodeMods_Scan(const std::filesystem::path& modDir);

enum class CodeModBuild
{
    NotNeeded,   // no code parts
    BuiltIn,     // the program was built with this mod as it is now
    Outdated,    // built with it, but its code parts changed since
    Missing,     // not built in
};

// Looks the mod folder up in the running release's "folder=fingerprint" list (the build
// writes it, runtime/cpu/ppc_context.h PPCRegionCode::codeMods).
CodeModBuild CodeMods_BuildState(const std::string& folder, const CodeModInfo& info);

// The code mods that are on for this release (config.ini's mod list and switches, mod.ini
// "releases"), in load order: what the game's code is built with
std::vector<std::filesystem::path> CodeMods_EnabledDirs(const std::string& releaseId);
// Which build of the game's code goes with these code mods (in load order): "" for none (the
// plain game), else 12 hex digits of a hash of each one's "folder=fingerprint" in order, so
// another set, order or version of a mod's code is another build (runtime/cpu/game_dll.cpp
// keeps one library per set: switching back to a set built before needs no rebuild)
std::string CodeMods_ProfileId(const std::vector<std::filesystem::path>& modDirs);
// The same from each mod's folder name and fingerprint (CodeModInfo, already scanned)
std::string CodeMods_ProfileIdOf(const std::vector<std::pair<std::string, std::string>>& folderFingerprints);
