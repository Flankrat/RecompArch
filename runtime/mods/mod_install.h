// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Mod installer: unpacks a mod archive (a GameBanana download or a file the player picked),
// sorts what it holds into mod folders and texture packs, and keeps a record of what each
// GameBanana mod put where so it can be updated or taken away again.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#include "image_patch.h"

// Where the archive came from and what to call it.
struct InstallSource
{
    uint64_t modId = 0;     // GameBanana mod; 0 for an archive picked from disk
    uint64_t fileId = 0;    // GameBanana file of that mod
    std::string name;       // shown name of the mod
    std::string author;     // written to a generated mod.ini
    std::string version;    // written to a generated mod.ini and kept in the record
    std::string fileName;   // the downloaded file's name, kept in the record
    int64_t fileAdded = 0;  // upload time, Unix seconds, kept in the record
};

// The folders and game the install is for.
struct InstallTargets
{
    std::filesystem::path modsDir, texturesDir;
    std::string gameId;                   // release ID; ID folder of packs without their own
    std::vector<std::string> discFiles;   // game files, relative to the disc's files/
    bool recycle = true;                  // Windows: removed folders go to the Recycle Bin
    std::filesystem::path discImage;      // the player's disc image, empty when unknown
    // turns whole-image patches into game files; empty: such patches are refused
    std::function<ImagePatchResult(const std::vector<ImagePatchJob>&, std::atomic<bool>*,
                                   const ImagePatchStatus&)>
        imagePatch;
    ImagePatchStatus status;              // progress text, handed to imagePatch
};

struct InstallResult
{
    bool ok = false;
    bool needsImage = false;               // retry with InstallTargets::discImage set
    std::string message;                   // one-line outcome
    std::vector<std::string> modFolders;   // made below modsDir, in order
    std::vector<std::string> textureFolders;   // "<ID folder>/<pack>" below texturesDir
    std::vector<std::string> notes;        // further remarks for the player
};

// One entry of mods/gamebanana.json.
struct InstalledMod
{
    uint64_t modId = 0, fileId = 0;
    std::string name, version, fileName, date;
    int64_t fileAdded = 0;
    std::vector<std::string> mods;       // folder names below modsDir
    std::vector<std::string> textures;   // "<ID folder>/<pack>" below texturesDir
};

// Installs one archive (ZIP, 7z, RAR). Slow: call it from a worker thread; cancel may be set
// from another thread.
InstallResult ModInstall_Archive(const std::filesystem::path& archive, const InstallSource& source,
                                 const InstallTargets& targets, std::atomic<bool>* cancel = nullptr);

// The install records kept in modsDir (an older gamebanana.ini is converted on first read).
std::vector<InstalledMod> ModInstall_Records(const std::filesystem::path& modsDir);

// Takes away every folder the record of modId names, then the record.
bool ModInstall_Remove(const InstallTargets& targets, uint64_t modId, std::string& message);

// Takes away one folder of modsDir (with its whole record when that is all the record has).
bool ModInstall_RemoveFolder(const InstallTargets& targets, const std::string& folder, std::string& message);

// The texture pack folder for the configured value (empty: the default place).
std::filesystem::path ModInstall_TexturesDir(const std::string& configuredDir);

// Game file paths of an installed disc, read from <dataDir>/sys/fst.bin.
std::vector<std::string> ModInstall_DiscFiles(const std::filesystem::path& dataDir);
