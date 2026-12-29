// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// Installing a game from its disc. For GameCube and Wii, the image (in any format nod can
// read) is turned into an ordinary folder that the game loads its data from while running;
// once that is done the image itself is no longer used. The folder holds:
//   <dest>/sys/       boot.bin, bi2.bin, apploader.img, main.dol, fst.bin - the headers of the
//                     data partition
//   <dest>/           ticket.bin, tmd.bin, cert.bin, h3.bin - Wii discs only, as nod returns them
//   <dest>/files/     every file of the partition, in its folder structure
//   <dest>/disc/      header.bin, region.bin, unencrypted.bin - the start of the disc that is
//                     not encrypted; ra_hash.txt - the disc's RetroAchievements hash;
//                     source_image.txt - where the image was, for mods that patch whole images
// Xbox and Xbox 360 discs (cores/xbox, cores/x360) go through xbox_disc.cpp: their files are
// copied unchanged (default.xex or default.xbe in the top folder) and a kReleaseMarker file
// (releases.h) records the release ID and the disc's title ID.
// A small console's game (rom_games.h) is copied unchanged, with a kReleaseMarker file: one file, or a disc
// image's or a game folder's files (rom_sets.h).
// An unpacked GameCube or Wii disc (its sys/main.dol, as Dolphin writes it: disc_folder.h) gives the same install as its image, without
// ra_hash.txt and source_image.txt.
// Either way the output goes to "<dest>.partial" beside dest first. Only a finished copy takes
// dest's place (a previous install is first renamed out of the way, then deleted), so an
// install that fails or is cancelled can never leave a partly written game in dest.

// What an install may need from the player besides the game and its console's key file (locked_games.h): asked for once, used for that
// install and never kept
enum class InstallNeeds
{
    Nothing,
    Licence,   // the game's own licence file
    DiscKey,   // a disc image's own key file
    Seeds,     // a 3DS seeddb.bin with the game's seed
    Title,     // which of a disc's games: one of `titles`
};
struct InstallQuestion
{
    InstallNeeds what = InstallNeeds::Nothing;
    std::string text;                                       // for the player, whole sentences
    std::vector<std::pair<uint64_t, std::string>> titles;
};
struct InstallAnswers
{
    std::filesystem::path licence, discKey, seeds;
    uint64_t title = 0;
    std::string titleName;
};

struct InstallProgress
{
    std::atomic<uint64_t> done{ 0 };      // bytes written so far
    std::atomic<uint64_t> total{ 0 };     // bytes to write, set once the file table was read
    std::atomic<bool> cancel{ false };    // set by the caller to stop the install
    InstallAnswers answers;               // set by the caller before the install
    InstallQuestion question;             // after an install that failed: what the player can add (then install again with the answer)
    std::string note;                     // once it ended with Ok: what the player should know all the same (whole sentences), or ""
};

enum class InstallResult
{
    Ok,
    OpenFailed,      // the file isn't a disc image that can be read
    NotSupported,    // a disc of a game this build has no recipe for
    WrongVersion,    // known game ID; main.dol is from another disc edition, not the compiled-for one
    WriteFailed,     // the destination couldn't be written
    Canceled,        // InstallProgress::cancel was set
};

// The game ID of a disc image. For GameCube and Wii it is the six-character code at the start of
// the disc header. For Xbox it is the ID of the release that matches the image; a game that no
// release covers gets its title ID in hexadecimal instead. A small console's game file: its
// console's letters and its CRC-32 (rom_games.h). "" if the image can't be opened.
std::string Install_GameId(const std::filesystem::path& image);
// The console whose key file is all that is missing to read an image (player_key.h PlayerKeyInfo::console: "Wii"),
// for one Install_GameId gives "" for; else "". id, title: from the part of the image that isn't encrypted; "" where
// there is none (a Wii disc as GCZ packs it as well)
std::string Install_NeedsKey(const std::filesystem::path& image, std::string& id, std::string& title);
// The same for a caller with a window: such a game file is read through for its ID, which takes a while when it has
// gigabytes. done counts the bytes, cancel stops it ("" then); both may be null
std::string Install_GameId(const std::filesystem::path& image, std::atomic<uint64_t>* done, const std::atomic<bool>* cancel);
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
InstallResult Install_Run(const std::filesystem::path& image, const std::filesystem::path& dest, InstallProgress& progress,
                          std::string& error, bool anyGame = false,
                          std::filesystem::path* installedTo = nullptr);

// The file patterns the installer accepts, separated by ';' (the Windows file dialog's filter,
// and the hub's library scan): the disc image formats, and an Xbox game's executable
extern const wchar_t* const kInstallImageFilter;
// The endings in it that come from the small consoles (Rom_Endings) and their encrypted games (LockedGame_Endings), without a dot
std::vector<std::string> Install_Endings();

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
// outOfMemory (may be null): set to true only when the buffer for the whole image could not be
// allocated, so a caller can retry in a way that needs less memory (image_patch.cpp goes
// through files on disk then); false for success and for every other failure. Callers decide
// on this flag, never on the wording of error.
bool Install_ReadIso(const std::filesystem::path& image, std::vector<uint8_t>& out, std::string& error,
                     std::atomic<bool>* cancel = nullptr, bool* outOfMemory = nullptr);
// Test only: the next Install_ReadIso call that gets as far as allocating its buffer acts as if
// that allocation threw std::bad_alloc (one call; the flag then clears itself). Nothing in the
// program calls it; when it isn't called, Install_ReadIso pays one relaxed atomic load.
void Install_TestFailNextAlloc();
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
