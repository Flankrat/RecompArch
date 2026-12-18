// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct GameInfo;

// The known releases of every game compiled into this executable. Each game describes its own
// releases in recipes/<console>/<game>/releases.inc, and CMake collects all of those files into
// game_registry.cpp. One executable therefore runs all of these games: Release_Find looks up the
// game ID of the installed disc, and the release it returns tells which game to start, which
// region settings to use and which file manifest to check the data against.

struct KnownFile
{
    const char* path;   // relative to the install folder, '/' separated ("sys/main.dol")
    uint64_t size;      // size in bytes
    const char* sha1;   // SHA-1 of the contents, lowercase hex
};

struct GameRelease
{
    const char* gameId;         // the disc's game ID, e.g. RENE8P
    const char* name;           // which release this is, e.g. USA
    uint64_t titleId;           // title ID: an Xbox / Xbox 360 disc's, or for a Wii game its Wii
                                // title ID (the save path is built from it, and ES hands it to
                                // the game); 0 when there is none or it is not known yet
    // the region settings the game is run with
    const char* area;
    const char* model;
    const char* code;
    const char* video;
    const char* game;
    uint8_t country;
    const KnownFile* files;     // the file manifest of a correct install
    size_t fileCount;           // its length (0: no manifest yet)
    const GameInfo* gameInfo;   // the game this release belongs to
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

// The release with this game ID (built-in or experimental), or null
const GameRelease* Release_Find(const std::string& gameId);
// The release of an Xbox or Xbox 360 game (core "core_xbox" / "core_x360") with this title
// ID. A release whose title ID isn't known yet (0 in recipe.json: the game is being added)
// stands for any title of its core, so its first disc can be installed.
const GameRelease* Release_FindTitle(const char* core, uint32_t titleId);
// Works out which release a folder of installed game data belongs to. For GameCube and Wii
// data the ID comes from sys/boot.bin; for Xbox and Xbox 360 data it is the release ID the
// installer stored in the kReleaseMarker file. Returns "" when the folder has neither.
std::string Release_InstalledId(const std::filesystem::path& data);
// file in installed data of another core's game that holds its release ID
inline constexpr const char* kReleaseMarker = "recomparch_release.txt";
// Every installed release under gameDir: gameDir/<game ID>/ (where installs go, one folder
// per release) and the older single-game layout gameDir/extracted/DATA. Only releases of
// games in this exe count. Sorted by folder.
std::vector<std::filesystem::path> Release_FindInstalls(const std::filesystem::path& gameDir);
