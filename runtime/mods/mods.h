// SPDX-License-Identifier: GPL-3.0-or-later
// Mod folders: where they are, what each one holds, the order they load in, and the overlay
// that tells the disc layer which game files a mod replaces or patches.
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// ==== Host path helper ====

// On Windows the extended-length spelling of path, which lifts the 260-character limit; elsewhere path unchanged.
std::filesystem::path Mods_LongPath(const std::filesystem::path& path);

// ==== Mod folder locations ====

// Folder that receives newly installed mods.
std::filesystem::path Mods_MainDir(const std::string& userDir);
// Every folder searched for mods, most preferred first.
std::vector<std::filesystem::path> Mods_Roots(const std::string& userDir);
// Folder passed with the --mods flag on the command line; an empty string removes it again.
void Mods_SetDirOverride(const std::string& cmdLineDir);

// ==== One mod on disk, and the list the game runs with ====

struct ModInfo
{
    // State for the current start
    bool enabled = true;                 // turned on by the user
    bool forRelease = true;              // fits the release being booted
    std::vector<std::string> releases;   // upper-case release ids it is meant for; empty = any release

    // Text from the mod's own description
    std::string title;
    std::string version;
    std::string author;
    std::string description;

    // Location on the host
    std::string folder;               // folder name in UTF-8, also the key used by ModSetting
    std::filesystem::path root;       // content top; paths below it map to disc paths
    std::filesystem::path dir;        // the folder of the mod itself
    size_t fileCount = 0;             // regular files counted below root
};

// Remembers which mod list the running game was booted with.
void Mods_SetLoaded(std::vector<ModInfo> modList);
const std::vector<ModInfo>& Mods_Loaded();

// ==== What the user picked for each mod ====

// Stored on/off choice for a single mod folder.
struct ModSetting
{
    std::string folder;
    bool enabled = true;
};

// Builds the config.ini entries for a mod list.
std::vector<ModSetting> Mods_Settings(const std::vector<ModInfo>& modList);
// For an install that yielded two or more variant folders (installer order): the first is put in the
// saved order ahead of the others, unless already known to the settings (then it keeps its place),
// and is always left switched on, since the rest are appended switched off and one variant has to be
// on. Fewer than two folders: no change.
void Mods_PlaceInstalledVariants(std::vector<ModSetting>& saved, const std::vector<std::string>& newFolders);
// Lists mods sitting directly inside each search folder, in saved order first, unknown ones after.
std::vector<ModInfo> Mods_Scan(const std::vector<std::filesystem::path>& searchDirs, const std::vector<ModSetting>& saved,
                               const std::string& releaseId);

// ==== Replacing disc files ====

// Host-side stand-in for one disc file.
struct ModOverride
{
    std::filesystem::path host;   // host file read instead of the disc file
    uint64_t size = 0;            // byte length
    size_t mod = 0;               // index of the mod in the list passed to Mods_BuildOverlay
};

// Folder for patched copies; by default one inside the system temp folder.
void Mods_SetCacheDir(const std::filesystem::path& cacheDir);
// Each disc path a mod touches (written as in gameFilePaths), mapped to the host file that replaces it.
std::map<std::string, ModOverride> Mods_BuildOverlay(const std::vector<ModInfo>& modList, const std::vector<std::string>& gameFilePaths,
                                                     const std::filesystem::path& installedFilesDir = {});
