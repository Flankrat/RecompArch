// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct GameInfo;

// The releases of every game in this exe (recipes/<console>/<game>/releases.inc, collected by CMake into
// game_registry.cpp). One exe plays all of them: the installed disc's game ID picks the
// release, its game and its recompiled code (runtime/region.cpp).

struct KnownFile
{
    const char* path;
    uint64_t size;
    const char* sha1;   // hex
};

struct GameRelease
{
    const char* gameId;     // RENE8P
    const char* name;       // USA
    uint64_t titleId;       // 00010000 + the first four characters of the game ID
    // system settings of a console of that region (setting.txt, SYSCONF IPL.SADR)
    const char* area;
    const char* model;
    const char* code;
    const char* video;
    const char* game;
    uint8_t country;
    // every installed file (tools/gen_file_manifest.py): path, size, SHA-1
    const KnownFile* files;
    size_t fileCount;
    const GameInfo* gameInfo;   // the game this is a release of
};

extern const GameRelease* const kReleases[];   // every release of every built-in game
extern const size_t kReleaseCount;
// Every release this exe can play: the built-in ones (kReleases), then those of the
// experimental games installed in the hub (local_games.h). Release_Find searches both.
size_t Release_Count();
const GameRelease* Release_At(size_t i);

// A release made from another release's installed disc plus a mod's own download, like
// Project+ (the USA Brawl disc + Project+'s SD card files): recipe.json releases with a
// "base". The launcher sets it up from the zip the player downloaded (tools/mod_release.py).
struct ModRelease
{
    const char* gameId;     // RSBEPP
    const char* base;       // the disc it is made from: RSBE01
    const char* name;       // Project+
    const char* site;       // where players get it ("" if the recipe names none)
    const GameInfo* gameInfo;
};
extern const ModRelease kModReleases[];
extern const size_t kModReleaseCount;

const GameRelease* Release_Find(const std::string& gameId);
// The release of an Xbox or Xbox 360 game (core "core_xbox" / "core_x360") with this title
// ID. A release whose title ID isn't known yet (0 in recipe.json: the game is being added)
// stands for any title of its core, so its first disc can be installed.
const GameRelease* Release_FindTitle(const char* core, uint32_t titleId);
// Game ID of installed game data (sys/boot.bin; for games of other cores the release ID in
// kReleaseMarker, written by the installer), or an empty string
std::string Release_InstalledId(const std::filesystem::path& data);
// file in installed data of another core's game that holds its release ID
inline constexpr const char* kReleaseMarker = "recomparch_release.txt";
// Every installed release under gameDir: gameDir/<game ID>/ (where installs go, one folder
// per release) and the older single-game layout gameDir/extracted/DATA. Only releases of
// games in this exe count. Sorted by folder.
std::vector<std::filesystem::path> Release_FindInstalls(const std::filesystem::path& gameDir);
