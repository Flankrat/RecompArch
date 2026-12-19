// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Mods made as a patch for the whole disc image (an .xdelta/.bps/.ups/.ips of the .iso, the
// way many GameCube/Wii mods are shared) become ordinary mods: the patch is applied to the
// user's own image (read as a plain ISO by nod, whatever its format), and the game files the
// patched image has that differ from the install are written out as the mod's files/ (plus
// sys/main.dol when the program changes: a code mod, built in like any other).
// A patch that doesn't fit the image may still be one for main.dol: then that is tried.
//
// Memory: the image and the patched copy are about two images' worth (3 GB for a GameCube
// game, 10 GB for a Wii disc). On a PC with less than 12 GB of RAM, or when they wouldn't fit
// in three quarters of it, both go through temporary files mapped into memory instead
// (runtime/mods/file_map.h): the system keeps only the parts in use in memory. That is slower
// and needs free disk space next to the mods; the user is told while it runs and afterwards.
// If the in-memory way runs out of memory anyway, it is done again through files.
//
// runtime/mods/mod_install.cpp calls this through InstallTargets::imagePatch, so the mod
// installer and its tests don't need the disc reader.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// One patch for the whole image and the folder its files go to.
struct ImagePatchJob
{
    std::filesystem::path patch, outDir;
};

struct ImagePatchResult
{
    std::vector<std::string> why;   // per job: "" when it was applied, else why not
    std::string note;               // for the user afterwards ("" when nothing to say)
};

// What the conversion is doing, for the progress line ("Reading the disc image...").
using ImagePatchStatus = std::function<void(const std::string&)>;

enum class ImagePatchMemory
{
    Auto,   // the rule above
    Ram,    // in memory (falls back to files if memory runs out)
    Disk,   // through files (tests)
};

// The image the game in installDir was installed from, when known and still there (else
// empty: the Mods tab asks for it).
std::filesystem::path ImagePatch_SourceImage(const std::filesystem::path& installDir);
// Remembers image as that image after checking it is the installed game (gameId): "" when
// done, else why not.
std::string ImagePatch_SetSourceImage(const std::filesystem::path& installDir, const std::filesystem::path& image,
                                      const std::string& gameId);

// Whether an image of discSize bytes is patched through files on a PC with totalMemory
// bytes of RAM (0: unknown, so through files).
bool ImagePatch_UseDisk(uint64_t discSize, uint64_t totalMemory);

// Applies each job's patch to image (read once) and writes the files it changes (compared
// with the install in installDir) below the job's folder. Temporary files go to workDir
// (made and removed here). status may be empty.
ImagePatchResult ImagePatch_Convert(const std::filesystem::path& image, const std::filesystem::path& installDir,
                                    const std::filesystem::path& workDir, const std::vector<ImagePatchJob>& jobs,
                                    std::atomic<bool>* cancel = nullptr, const ImagePatchStatus& status = {},
                                    ImagePatchMemory memory = ImagePatchMemory::Auto);
