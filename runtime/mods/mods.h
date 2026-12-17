// SPDX-License-Identifier: GPL-2.0-only
// Mod folders: where they are, what each one holds, the order they load in, and the overlay
// that tells the disc layer which game files a mod replaces or patches.
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// One mod folder as a scan found it
struct ModInfo
{
    std::string folder;               // directory name as UTF-8, matched against saved settings
    std::filesystem::path dir;        // the folder itself
    std::filesystem::path root;       // content root; paths below it are read as disc paths
    std::string title, author, version, description;
    std::vector<std::string> releases;   // upper case; empty: any release
    bool enabled = true;
    bool forRelease = true;
    size_t fileCount = 0;             // regular files below root
};

// Saved enable flag for one mod, tied to its directory name
struct ModSetting
{
    std::string folder;
    bool enabled = true;
};

// Where the bytes of one replaced or patched disc file come from
struct ModOverride
{
    std::filesystem::path host;
    uint64_t size = 0;
    size_t mod = 0;   // index into the list given to Mods_BuildOverlay
};

// Candidate places to look for mods, highest priority first
std::vector<std::filesystem::path> Mods_Roots(const std::string& configuredDir);
// The --mods flag; an empty string drops it
void Mods_SetDirOverride(const std::string& dir);
// The folder new mods go into
std::filesystem::path Mods_MainDir(const std::string& configuredDir);

// Lists the mods directly inside the given places, ordered as the saved settings ask (the rest after)
std::vector<ModInfo> Mods_Scan(const std::vector<std::filesystem::path>& roots, const std::vector<ModSetting>& settings,
                               const std::string& gameId);
// The on/off list to store back in config.ini
std::vector<ModSetting> Mods_Settings(const std::vector<ModInfo>& mods);
// After one install made several variant folders (in the installer's order): the first variant
// gets a place in the saved order ahead of the others (switched on, unless the settings already
// had it), and every other variant moves to the end, switched off. Fewer than two folders: no change.
void Mods_PlaceInstalledVariants(std::vector<ModSetting>& settings, const std::vector<std::string>& variantFolders);
// The list the game started with
void Mods_SetLoaded(std::vector<ModInfo> mods);
const std::vector<ModInfo>& Mods_Loaded();

// Disc path (as given in discFiles) -> the file to read instead
std::map<std::string, ModOverride> Mods_BuildOverlay(const std::vector<ModInfo>& mods, const std::vector<std::string>& discFiles,
                                                     const std::filesystem::path& discFilesDir = {});
// Folder for patched results (default: a folder in the system temp folder)
void Mods_SetCacheDir(const std::filesystem::path& dir);

// Windows: the extended-length form of p (no 260-character limit); elsewhere p itself
std::filesystem::path Mods_LongPath(const std::filesystem::path& p);
