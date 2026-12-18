
// SPDX-License-Identifier: GPL-2.0-only
// Mod folders: where they are, what each one holds, the order they load in, and the overlay
// that tells the disc layer which game files a mod replaces or patches.
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// ---- Types ----

// Remembered on/off state of one mod, keyed by its folder name.
struct ModSetting
{
    std::string folder;
    bool enabled = true;
};

// One mod as found on disk by Mods_Scan.
struct ModInfo
{
    // Where it lives
    std::string folder;               // UTF-8 folder name; this is what ModSetting refers to
    std::filesystem::path dir;        // the mod's own directory
    std::filesystem::path root;       // top of its content; anything beneath is treated as a disc path
    size_t fileCount = 0;             // number of regular files under root

    // What it says about itself
    std::string title;
    std::string author;
    std::string version;
    std::string description;

    // Whether it applies
    std::vector<std::string> releases;   // upper-case release ids it targets; none listed means all
    bool forRelease = true;              // matches the game release being started
    bool enabled = true;                 // switched on in the settings
};

// The source of one disc file that a mod swaps out or patches.
struct ModOverride
{
    std::filesystem::path host;   // file on the host that stands in for the disc file
    uint64_t size = 0;            // its length in bytes
    size_t mod = 0;               // position of the owning mod in the vector given to Mods_BuildOverlay
};

// ---- Where mods live ----

// Folders searched for mods, best first.
std::vector<std::filesystem::path> Mods_Roots(const std::string& userDir);
// Command-line override of the mods folder; pass "" to clear it.
void Mods_SetDirOverride(const std::string& cmdLineDir);
// Folder that receives newly installed mods.
std::filesystem::path Mods_MainDir(const std::string& userDir);

// ---- Scanning and saved settings ----

// Finds the mods one level below each root. Saved settings decide the order; unlisted mods follow.
std::vector<ModInfo> Mods_Scan(const std::vector<std::filesystem::path>& searchDirs, const std::vector<ModSetting>& saved,
                               const std::string& releaseId);
// Turns a mod list back into the entries written to config.ini.
std::vector<ModSetting> Mods_Settings(const std::vector<ModInfo>& modList);
// Call after an install produced several variant folders, given in installer order. The first one is
// slotted into the saved order before the rest and enabled (unless settings already knew it); the
// others go to the end, disabled. With fewer than two folders nothing changes.
void Mods_PlaceInstalledVariants(std::vector<ModSetting>& saved, const std::vector<std::string>& newFolders);

// ---- The list in use ----

// Records the mod list the running game was started with.
void Mods_SetLoaded(std::vector<ModInfo> modList);
const std::vector<ModInfo>& Mods_Loaded();

// ---- Disc overlay ----

// Maps each affected disc path (spelled as in gameFilePaths) to the host file to use in its place.
std::map<std::string, ModOverride> Mods_BuildOverlay(const std::vector<ModInfo>& modList, const std::vector<std::string>& gameFilePaths,
                                                     const std::filesystem::path& installedFilesDir = {});
// Where patched copies are written; the default is a folder under the system temp directory.
void Mods_SetCacheDir(const std::filesystem::path& cacheDir);

// ---- Paths ----

// On Windows the extended-length spelling of path, which lifts the 260-character limit; elsewhere path unchanged.
std::filesystem::path Mods_LongPath(const std::filesystem::path& path);
