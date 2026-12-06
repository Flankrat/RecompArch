// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Installs the game data from the user's disc image (ISO, RVZ, WIA, WBFS, CISO, GCZ, ...)
// using nod. The output is the layout DolphinTool's "extract -g" produces, which the
// runtime reads:
//   <dest>/sys/{boot.bin,bi2.bin,apploader.img,main.dol,fst.bin}
//   <dest>/files/...                      (the data partition's file system)
//   <dest>/{ticket,tmd,cert,h3}.bin
//   <dest>/disc/{header,region}.bin
//   <dest>/disc/unencrypted.bin           (first 0x50000 bytes of the disc, for raw reads)
//   <dest>/disc/source_image.txt          (the image's path, for whole-image patch mods)
// so the disc image is not needed afterwards.
// Xbox and Xbox 360 games (cores/xbox, cores/x360) are installed by xbox_disc.cpp instead:
// the disc's files as they are (default.xex or default.xbe at the top), plus
// recomparch_release.txt (kReleaseMarker) with the release ID. Everything is written to <dest>.partial
// first and renamed at the end; it is removed again if the install fails or is canceled.

struct InstallProgress
{
    std::atomic<uint64_t> done{ 0 };     // bytes written
    std::atomic<uint64_t> total{ 0 };    // known once the file system has been read
    std::atomic<bool> cancel{ false };
};

enum class InstallResult
{
    Ok,
    OpenFailed,       // not a readable disc image
    WrongGame,        // not one of the supported releases (RENE8P, RENP8P, RENJ8P)
    WrongVersion,     // a supported game ID, but main.dol differs from the one this build was made from
    WriteFailed,
    Canceled,
};

// Game ID of the image (for an Xbox / Xbox 360 game: its release ID, or the title ID in hex
// when it is no supported game), or an empty string if it cannot be opened
std::string Install_GameId(const std::filesystem::path& image);
// Why a GameCube/Wii image can't be opened (nod's error), or "" when it can
std::string Install_OpenError(const std::filesystem::path& image);
// The game name in a GameCube/Wii image's disc header (UTF-8), or an empty string (an Xbox
// game, or an image that cannot be opened): names an experimental game's folder
std::string Install_GameTitle(const std::filesystem::path& image);
// A file in the root folder of a GameCube/Wii image's data partition (e.g. "opening.bnr", for
// the game list's banner), at most maxSize bytes; false if there is none or it can't be read
// (a Wii disc without the Wii common key, an Xbox game)
bool Install_ReadDiscFile(const std::filesystem::path& image, const std::string& name, std::vector<uint8_t>& out,
                          size_t maxSize = 4u << 20);

// anyGame: also a GameCube/Wii disc that is none of the supported games, unchecked (adding a
// new game: recomparch_install --new-game, before tools/new_game.py makes its recipe; the
// hub's installer: an experimental game, install/local_games.h)
// Another revision of a supported game's disc (same game ID, main.dol not the supported
// one) is refused (WrongVersion), except with anyGame in the hub: it is installed as a game of
// its own instead of dest, in LocalGames_VariantDir (install/local_games.h). installedTo:
// where it was installed (dest, or that).
InstallResult Install_Run(const std::filesystem::path& image, const std::filesystem::path& dest,
                          InstallProgress& progress, std::string& error, bool anyGame = false,
                          std::filesystem::path* installedTo = nullptr);

// File dialog filter description of the supported image types
extern const wchar_t* const kInstallImageFilter;

// The image a GameCube/Wii game was installed from (Install_Run writes its path to
// <install>/disc/source_image.txt; the Mods tab can set it), or empty when unknown or gone.
// Mods made as patches for the whole disc image are applied to it (runtime/mods/image_patch.h).
std::filesystem::path Install_SourceImage(const std::filesystem::path& installDir);
// RetroAchievements' hash of a disc image (rcheevos' rc_hash, GameCube or Wii by the disc), as
// RA identifies the game. An install keeps its disc's in disc/ra_hash.txt (achievements/
// achievements.cpp reads it); this makes it again from the image.
bool Install_RaHash(const std::filesystem::path& image, std::string& hash, std::string& error);
bool Install_SetSourceImage(const std::filesystem::path& installDir, const std::filesystem::path& image);

// A GameCube/Wii image (any format nod reads: ISO, RVZ, WBFS, ...) as the plain ISO a patch
// for the whole image is made for (Wii partitions encrypted, as on the disc).
bool Install_ReadIso(const std::filesystem::path& image, std::vector<uint8_t>& out, std::string& error,
                     std::atomic<bool>* cancel = nullptr);
// The same into size bytes at out (Install_DiscSize of the image: a mapped file, say).
bool Install_ReadIsoInto(const std::filesystem::path& image, uint8_t* out, uint64_t size, std::string& error,
                         std::atomic<bool>* cancel = nullptr);
// The plain ISO's size of an image (0 if it can't be opened), and whether the image file
// already is that plain ISO (an uncompressed .iso/.gcm of that size, so it can be read as is).
uint64_t Install_DiscSize(const std::filesystem::path& image);
bool Install_IsPlainIso(const std::filesystem::path& image);

// The files of an ISO held in memory (or mapped) that differ from an install: each changed
// or added file of its data partition is written to outDir/files/<path>, a changed main.dol
// to outDir/sys/main.dol; changed lists them (relative to outDir). Files the image no longer
// has are not listed (a mod can't remove files).
bool Install_DiffIso(const uint8_t* iso, uint64_t isoSize, const std::filesystem::path& installDir,
                     const std::filesystem::path& outDir, std::vector<std::string>& changed, std::string& error,
                     std::atomic<bool>* cancel = nullptr);
