// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "image_patch.h"

// Installs a downloaded mod archive (zip, 7z, RAR 4/5): unpacks it, finds what it holds and
// puts each part where the game loads it:
//  * game files (mirroring the disc's files/) and patches for them: the mod's folder goes to
//    mods/ (mods.h),
//  * code parts (main.dol, main.dol patches, hooks/*.cpp): with the mod, built in by
//    tools/build_generated.py --mod (or the launcher's Rebuild),
//  * a patch for the whole disc image: applied to the user's image and turned into the
//    game files it changes (image_patch.h),
//  * Dolphin-format textures (tex1_*.png/.dds): textures/<game ID>/<mod>/ (gx/hires.cpp).
// .dol/.elf programs and .ppf patches are refused. Dolphin settings and Gecko/Action Replay
// codes are skipped with a note. What was installed is recorded in mods/gamebanana.json for
// updates and removal.

struct InstallSource
{
    uint64_t modId = 0, fileId = 0;     // GameBanana ids (0: a local archive)
    std::string name;                   // the mod's name (folder name when the archive has none)
    std::string author;                 // written to mod.ini when the mod has none
    std::string version, fileName;
    int64_t fileAdded = 0;              // Unix time of the installed file
};

struct InstallTargets
{
    std::filesystem::path modsDir, texturesDir;
    std::string gameId;                 // installed release, the texture folder when a pack has none
    std::vector<std::string> discFiles; // paths of the disc's files relative to files/
    bool recycle = true;                // replaced and removed files go to the Recycle Bin (tests: deleted)
    // patches for the whole disc image: the image the game was installed from (empty when
    // unknown: the user is asked for it) and what turns them into files (image_patch.h's
    // ImagePatch_Convert for that image and install; unset: such patches are refused)
    std::filesystem::path discImage;
    std::function<ImagePatchResult(const std::vector<ImagePatchJob>&, std::atomic<bool>*, const ImagePatchStatus&)>
        imagePatch;
    ImagePatchStatus status;            // what a long step is doing, for the progress line (may be empty)
};

struct InstallResult
{
    bool ok = false;
    bool needsImage = false;            // a whole-image patch and no known disc image: ask, then retry
    std::string message;                // what happened, for the user
    std::vector<std::string> modFolders;   // folders in mods/ (more than one: the archive had variants)
    std::vector<std::string> textureFolders;   // folders in textures/ (relative)
    std::vector<std::string> notes;     // skipped parts
};

InstallResult ModInstall_Archive(const std::filesystem::path& archive, const InstallSource& source,
                                 const InstallTargets& targets, std::atomic<bool>* cancel = nullptr);

// mods/gamebanana.json: one record per installed GameBanana mod. Read as untrusted input:
// mods/textures hold only safe folder names right below mods/ and textures/<game ID>/
// (others are ignored). A gamebanana.ini from earlier versions is moved to the JSON file
// once (and kept as gamebanana.ini.bak).
struct InstalledMod
{
    uint64_t modId = 0, fileId = 0;
    std::string name, version, fileName, date;
    int64_t fileAdded = 0;
    std::vector<std::string> mods;       // folders in mods/
    std::vector<std::string> textures;   // folders in textures/ (relative)
};
std::vector<InstalledMod> ModInstall_Records(const std::filesystem::path& modsDir);
// Removes what a record installed (to the Recycle Bin) and the record.
bool ModInstall_Remove(const InstallTargets& targets, uint64_t modId, std::string& message);
// Removes one mod folder (to the Recycle Bin) and drops it from the records.
bool ModInstall_RemoveFolder(const InstallTargets& targets, const std::string& folder, std::string& message);

// textures/ next to the exe or game/textures (the configured texture_pack_dir wins)
std::filesystem::path ModInstall_TexturesDir(const std::string& configuredDir);
// The disc's file paths (relative to files/) from an installed sys/fst.bin
std::vector<std::string> ModInstall_DiscFiles(const std::filesystem::path& dataDir);
